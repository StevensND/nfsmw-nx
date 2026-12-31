#!/usr/bin/env python3
"""renut-ultimate port 1854 (2026-12-28): a console profile's samples put on source lines, and the time a thread waits at
each single load.

The sampling profiler (switch_profile_stacks) writes an address a sample. A core that is interrupted stops at the oldest
instruction that is not finished, so the samples pile up on what the core waits for: a load whose line is not in the cache
has hundreds of them, an addition next to it none. A profile by function, or a count of instructions, cannot show that.

A release NRO has no line table. This needs none in it: the NRO's code (.text lies in it as it is) is laid beside objects of
(nearly) the same sources compiled with -g1, which may be compiled later and one by one. Function by function, by the
linker map's section names: first runs of instructions that occur once in both, then the gaps with registers and frame
offsets left out, then the small gaps word by word. A sample whose instruction finds no partner is counted as "not placed"
and is in no table.

  python tools/profile_lines.py PROFILE [PROFILE ..] --nro app.nro --map app.map --objects DIR [--thread Main]
         [--from-report 2] [--min-fps 0] [--text app/generated] [--top 40] [--out FILE]
         [--counts BEFORE AFTER --frames N]

PROFILE   logs/rex/rex_profile.log of runs of that NRO. One thread alone (switch_profile_stacks_thread) gives some 30,000
          samples in five minutes, shared between all threads it is 700: too few for single instructions.
--objects a folder with .o / .obj files (looked for in its subfolders too): the hot copies are enough.
--text    where the generated files lie: a sample is booked to the innermost line in a function's file
          there, else in any file there, else to the innermost line of all.
--counts  two files of the PC build's block counts (banjo_hot_count), written N frames apart in the same scene: then the
          tables have the runs a frame and the cycles each time. The counts are the PC's: where it played something else
          than the console did, the cycles are off by that factor. The shares do not depend on them.

Two builds against each other (no objects needed): which part of a thread's change is the code's?

  python tools/profile_lines.py PROFILE_A [..] --nro a.nro --map a.map --against PROFILE_B [..] --nro2 b.nro --map2 b.map

One run a side can differ by some per cent with the same code (the scene moves, the memory is busier). Functions whose machine code is the
same in both builds (but for addresses the linker put in) are the control: what they gain or lose is the run's. Everything else is "changed";
the code's effect is changed against control, with an error from the counts and from the scatter between the reports. Look at the control's
share, and at its dearest functions: they have to do the same work in both builds (--helpers names those that do not).

What it cannot see: samples outside the given objects (the first lines of the output say how many), and why a load waits. A line can
be its neighbour's: the compiler books an instruction that serves two statements to one of them.
Prices found with it are in docs/game-code-ideas.md, "What pays, measured".
"""
import argparse
import bisect
import collections
import difflib
import glob
import math
import os
import re
import struct
import subprocess
import sys

_KIT = os.path.join(os.environ.get('DEVKITPRO', 'C:/devkitPro'), 'devkitA64', 'bin', 'aarch64-none-elf-addr2line')
ADDR2LINE = next((p for p in (_KIT + '.exe', _KIT, 'C:/devkitPro/devkitA64/bin/aarch64-none-elf-addr2line.exe')
                  if os.path.isfile(p)), 'aarch64-none-elf-addr2line')
HELPERS = r'rex_quiet|rex_call|_Z\d+Rex|RexKept'  # called by the generated code: how often is the rules' doing
GAME_CODE = re.compile(r'n_[0-9A-F]{8}\.h$|.*\.cpp$')  # the generated files that hold functions, not helpers
CONTEXT = 27  # the register that holds the PPCContext in the recompiled code of the Switch builds


# ---- A64 words -------------------------------------------------------------------------------------------------------
def kind(w):
    """the kind of an A64 instruction, as far as a table of samples needs it"""
    if (w >> 26) in (0x05, 0x25):
        return 'bl' if w >> 31 else 'b'
    if (w >> 24) == 0x54:
        return 'b.cond'
    if (w >> 25) & 0x3F == 0x1A:
        return 'cbz'
    if (w >> 25) & 0x3F == 0x1B:
        return 'tbz'
    if (w & 0xFF9FFC1F) == 0xD61F0000:
        return ('br', 'blr', 'ret', 'br')[(w >> 21) & 3]
    if w == 0xD503201F:
        return 'nop'
    if (w & 0xFFC00000) == 0xD5000000:
        return 'system'
    if (w >> 27) & 1 and not (w >> 25) & 1:
        simd, form = (w >> 26) & 1, (w >> 28) & 3
        rn = (w >> 5) & 31
        where = 'frame' if rn == 31 else 'context' if rn == CONTEXT else 'guest'
        if form == 0:
            return 'structure' if simd else 'exclusive'
        if form == 1 and not (w >> 24) & 1:
            return 'load constant'
        if form == 2:
            return ('load ' if (w >> 22) & 1 else 'store ') + where
        size, opc = w >> 30, (w >> 22) & 3
        if not simd and size == 3 and opc == 2:
            return 'prefetch'
        return ('load ' if (opc & 1 if simd else opc) else 'store ') + where
    if (w >> 25) & 7 == 7:
        return 'float, vector'
    if (w >> 26) & 7 == 4:
        return ('address', 'address', 'add', 'add', 'logic', 'constant', 'bit field', 'bit field')[(w >> 23) & 7]
    if (w >> 25) & 7 == 5:
        if not (w >> 28) & 1:
            return 'add' if (w >> 24) & 1 else 'logic'
        if (w >> 24) & 1:
            return 'multiply'
        return {2: 'compare', 4: 'select', 6: 'byte swap, shift'}.get((w >> 21) & 15, 'other')
    return 'other'


_JUMP = {'b': 0xFC000000, 'bl': 0xFC000000, 'b.cond': 0xFF00001F, 'cbz': 0xFF00001F, 'tbz': 0xFFF8001F, 'address': 0x9F00001F}


def exact(w):
    """the word without what the linker or another place in the file changes"""
    return w & _JUMP.get(kind(w), 0xFFFFFFFF)


def coarse(w):
    """the word without its registers and without frame offsets"""
    k = kind(w)
    if k in _JUMP:
        return k
    if k.startswith(('load ', 'store ')) or k == 'prefetch':
        if k.endswith('frame'):
            return k, w >> 30
        if (w >> 28) & 3 == 2:
            return w & 0xFFFF8000
        return w & 0xFFE0FC00 if (w >> 21) & 1 and not (w >> 24) & 1 else w & 0xFFFFFC00
    if (w >> 26) & 7 == 4:
        if k == 'constant':
            return w & 0xFFFFFFE0
        return (k, w >> 29) if k == 'add' and (w >> 5) & 31 == 31 else w & 0xFFFFFC00
    return w & 0xFFE0FC00


# ---- code beside code ------------------------------------------------------------------------------------------------
def _anchors(a, b, a0, a1, b0, b1, n):
    """starts of runs of n words that occur once in each part, in the same order in both (the longest such row)"""
    def once(x, s, e):
        d = {}
        for i in range(s, e - n + 1):
            t = tuple(x[i:i + n])
            d[t] = -1 if t in d else i
        return {t: i for t, i in d.items() if i >= 0}
    x, y = once(a, a0, a1), once(b, b0, b1)
    ends, at, back = [], [], {}
    for i, j in sorted((i, y[t]) for t, i in x.items() if t in y):
        q = bisect.bisect_left(ends, j)
        if q == len(ends):
            ends.append(j)
            at.append((i, j))
        else:
            ends[q], at[q] = j, (i, j)
        back[i, j] = at[q - 1] if q else None
    row, c = [], at[-1] if at else None
    while c:
        row.append(c)
        c = back[c]
    return row[::-1]


def _lay(a, b):
    out = {}

    def part(a0, a1, b0, b1, n):
        if a1 <= a0 or b1 <= b0:
            return
        shorter = n // 2 if n > 3 else 2
        row = _anchors(a, b, a0, a1, b0, b1, n)
        if not row:
            if n > 2:
                part(a0, a1, b0, b1, shorter)
                return
            while a0 < a1 and b0 < b1 and a[a0] == b[b0]:
                out[a0] = b0
                a0, b0 = a0 + 1, b0 + 1
            while a1 > a0 and b1 > b0 and a[a1 - 1] == b[b1 - 1]:
                a1, b1 = a1 - 1, b1 - 1
                out[a1] = b1
            return
        x, y = a0, b0
        for i, j in row:
            if i < x or j < y:
                continue
            part(x, i, y, j, shorter)
            x, y = i, j
            while x < a1 and y < b1 and a[x] == b[y]:
                out[x] = y
                x, y = x + 1, y + 1
        part(x, a1, y, b1, shorter)
    part(0, len(a), 0, len(b), 8)
    return out


def align(wa, wb):
    """{index in wa: index in wb}, increasing in both: the same instruction in two compilations of nearly the same text"""
    out = _lay([exact(w) for w in wa], [exact(w) for w in wb])
    ca, cb = [coarse(w) for w in wa], [coarse(w) for w in wb]

    def gaps():
        i0 = j0 = -1
        for i in sorted(out) + [len(wa)]:
            j = out[i] if i < len(wa) else len(wb)
            if i - i0 > 1 and j - j0 > 1:
                yield i0 + 1, i, j0 + 1, j
            i0, j0 = i, j
    for a0, a1, b0, b1 in list(gaps()):
        for i, j in _lay(ca[a0:a1], cb[b0:b1]).items():
            out[a0 + i] = b0 + j
    for a0, a1, b0, b1 in list(gaps()):
        if a1 - a0 <= 600 and b1 - b0 <= 600:
            for i, j, n in difflib.SequenceMatcher(None, ca[a0:a1], cb[b0:b1], False).get_matching_blocks():
                for z in range(n):
                    out[a0 + i + z] = b0 + j + z
    return out


# ---- files -----------------------------------------------------------------------------------------------------------
def read_reports(paths, thread, first, min_fps):
    """[({address: samples}, cycles a frame of the thread or None)] of each report that counts"""
    out = []
    want = re.compile(thread)
    for path in paths:
        n, fps, mhz, on, seen = 0, 0.0, 0.0, False, False
        for l in open(path, encoding='utf-8', errors='replace'):
            m = re.match(r'==== [\d.]+ s \| mode: ([^|]*?) \| game ([\d.]+) fps', l)
            if l.startswith('==== '):
                fps = float(m.group(2)) if m else 0.0
                ok = m is not None and m.group(1) == 'normal' and fps > min_fps
                n += ok
                seen = ok and n > first
                if seen:
                    out.append((collections.Counter(), []))
                on = False
                continue
            m = re.match(r'\s+clocks: CPU ([\d.]+) MHz', l)
            if m:
                mhz = float(m.group(1))
                continue
            m = re.match(r'-- thread \d+ "([^"]*)": CPU ([\d.]+)%', l)
            if m:
                on = seen and want.search(m.group(1)) is not None
                if on and fps and mhz:
                    out[-1][1].append(float(m.group(2)) / 100 * mhz * 1e6 / fps)
                continue
            if l.startswith('-- '):
                on = False
                continue
            m = re.match(r'\s+[\d.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)', l) if on else None
            if m:
                out[-1][0][int(m.group(1), 16)] += int(m.group(2))
    return [(c, sum(y) if y else None) for c, y in out]


def read_profiles(paths, thread, first, min_fps):
    """({address: samples}, cycles a frame of the thread or None, reports used)"""
    r = read_reports(paths, thread, first, min_fps)
    samples = collections.Counter()
    for c, _ in r:
        samples.update(c)
    y = [c for _, c in r if c is not None]
    return samples, sum(y) / len(r) if y else None, len(r)


def read_map(path, files=False):
    """[(address, size, section name)] of the code sections, by address; files: (.., .., name, the object it came from)"""
    out, name = [], None
    for l in open(path, encoding='utf-8', errors='replace'):
        m = re.match(r' (\.text\S*)(?:\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*))?$', l.rstrip())
        if m:
            name = m.group(1)
            if m.group(2) is None:
                continue
            at, size, obj = m.group(2, 3, 4)
        else:
            m = re.match(r'\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$', l.rstrip()) if name else None
            if not m:
                name = None
                continue
            at, size, obj = m.group(1, 2, 3)
        if int(size, 16):
            out.append((int(at, 16), int(size, 16), name) + ((re.sub(r'.*[/\\\\(]', '', obj).rstrip(')'),) if files else ()))
        name = None
    return sorted(out)


def read_nro(path):
    """the code of an NRO: address 0 of the linker map is its first byte"""
    d = open(path, 'rb').read()
    if d[16:20] != b'NRO0':
        sys.exit('%s: not an NRO' % path)
    at, size = struct.unpack_from('<II', d, 0x20)
    return b'\0' * at + d[at:at + size]


def code_sections(path):
    """{section name: its bytes} of an object"""
    d = open(path, 'rb').read()
    if d[:5] != b'\x7fELF\x02':
        return {}
    head = struct.unpack_from('<Q', d, 40)[0]
    n, names = struct.unpack_from('<HH', d, 60)
    s = [struct.unpack_from('<IIQQQQIIQQ', d, head + 64 * i) for i in range(n)]
    out = {}
    for x in s:
        if x[1] == 1 and x[2] & 4 and x[5]:
            a = s[names][4] + x[0]
            out[d[a:d.index(b'\0', a)].decode()] = d[x[4]:x[4] + x[5]]
    return out


def lines_of(obj, section, offsets):
    """{offset: [(file, line), ..] from the innermost outwards}"""
    r = subprocess.run([ADDR2LINE, '-e', obj, '-j', section, '-i', '-a'], input=''.join('0x%x\n' % o for o in offsets),
                       capture_output=True, text=True, errors='replace').stdout
    out, cur = {}, None
    for l in r.splitlines():
        if re.match(r'0x[0-9a-f]+$', l):
            cur = out.setdefault(int(l, 16), [])
        elif cur is not None:
            f, _, n = re.sub(r' \(discriminator \d+\)$', '', l).rpartition(':')
            cur.append((f.replace('\\', '/'), int(n) if n.isdigit() else 0))
    return out


def read_counts(before, after):
    """{(function, block): entries between the two files}"""
    def one(p):
        return {(a[0], int(a[1])): int(a[2]) for a in (l.split() for l in open(p) if l[0] != '#') if len(a) == 3}
    a, b = one(before), one(after)
    return {k: v - a.get(k, 0) for k, v in b.items() if v > a.get(k, 0)}


def hits(text):
    """line number -> (block, which of the places with that number) of a generated file, by its s.Hit(k); None outside"""
    out, cur, n = [None], None, 0
    for l in text:
        if l and l[0] not in '\t #/' and (l.rstrip().endswith('{') or l[0] == '}'):
            cur = None
        m = re.search(r'\bs\.Hit\((\d+)\)', l)
        if m:
            n += 1
            cur = int(m.group(1)), n
        out.append(cur)
    return out


def shares(pieces):
    """{piece: its share of the block's runs}. pieces: {(place, chain of calls): instructions}. Places of the text (the
    turns of a loop written out) share evenly. At one place, pieces of like size are copies and share evenly; one under a
    third of the largest is a part of the block that the compiler booked under another chain: it runs with the block."""
    by = collections.defaultdict(dict)
    for (place, chain), n in pieces.items():
        by[place][chain] = n
    out = {}
    for place, d in by.items():
        whole = [c for c, n in d.items() if 3 * n >= max(d.values())]
        for c in d:
            out[place, c] = 1 / len(by) / (len(whole) if c in whole else 1)
    return out


# ---- the work --------------------------------------------------------------------------------------------------------
class Placed:
    """one sampled instruction with its line"""
    __slots__ = ('samples', 'address', 'word', 'file', 'line', 'text', 'runs')


def place(samples, nro, sections, objects, text_dir, counts, frames):
    starts = [s[0] for s in sections]
    per = collections.defaultdict(collections.Counter)
    for pc, n in samples.items():
        i = bisect.bisect_right(starts, pc) - 1
        if i >= 0 and pc < sections[i][0] + sections[i][1]:
            per[sections[i]][pc] += n
    files, out = {}, []
    if text_dir:
        for p in glob.glob(os.path.join(text_dir, '**', '*'), recursive=True):
            if p.endswith(('.h', '.cpp', '.inc')):
                files[os.path.basename(p)] = p
    have = {}
    for p in objects:
        for name in code_sections(p):
            have.setdefault(name, p)
    no_object = 0
    text, blocks = {}, {}

    def source(f):
        if f not in text:
            text[f] = open(files[f], encoding='utf-8', errors='replace').read().split('\n') if f in files else []
            blocks[f] = hits(text[f])
        return text[f]
    for (at, size, name), c in sorted(per.items()):
        if name not in have:
            no_object += sum(c.values())
            continue
        obj = have[name]
        code = code_sections(obj)[name]
        mine = struct.unpack('<%dI' % (len(code) // 4), code[:len(code) // 4 * 4])
        theirs = struct.unpack_from('<%dI' % (size // 4), nro, at)
        pair = align(theirs, mine)
        got = {pc: 4 * pair[(pc - at) // 4] for pc in c if (pc - at) // 4 in pair}
        lines = lines_of(obj, name, range(0, len(mine) * 4, 4) if counts else sorted(set(got.values())))

        def pick(offset):
            chain = [(os.path.basename(f), n) for f, n in lines.get(offset, [])]
            for wanted in (GAME_CODE, re.compile('')):  # an inline helper of a header belongs to the game code that uses it
                for k, (f, n) in enumerate(chain):
                    if f in files and n and wanted.match(f):
                        return f, n, tuple(chain[k + 1:])
            return chain[0] + ((),) if chain else ('?', 0, ())
        share, key = {}, {}
        if counts:
            pieces = collections.defaultdict(collections.Counter)
            for o in range(0, len(mine) * 4, 4):
                f, n, chain = pick(o)
                source(f)
                h = blocks[f][n] if n < len(blocks[f]) else None
                if h:
                    key[o] = (f, h[0]), (h[1], chain)
                    pieces[f, h[0]][h[1], chain] += 1
            share = {b: shares(d) for b, d in pieces.items()}
        for pc, n in c.items():
            x = Placed()
            x.samples, x.address, x.word, x.runs = n, pc, struct.unpack_from('<I', nro, pc)[0], None
            x.file, x.line, x.text = None, 0, ''
            if pc in got:
                x.file, x.line, _ = pick(got[pc])
                if not x.line:  # assembler, or code without a line: by its function
                    x.file = re.sub(r'^\.text\.(?:unlikely\.|hot\.|startup\.|exit\.)?', '', name)
                t = source(x.file)
                x.text = t[x.line - 1].strip() if 0 < x.line <= len(t) else ''
                if got[pc] in key:
                    b, piece = key[got[pc]]
                    m = re.match(r'n_([0-9A-F]{8})\.h$', b[0])
                    v = counts.get(('sub_' + m.group(1), b[1]), 0) if m else 0
                    x.runs = v * share[b][piece] / frames if v else None
            out.append(x)
    return out, no_object


def report(rows, no_object, samples, cycles, top, say):
    total = sum(samples.values())
    placed = [x for x in rows if x.file]
    n = sum(x.samples for x in placed)
    say('%d samples; in the given objects %d, of these on a line %d (%.1f %% of all), not placed %d; in code without an object %d'
        % (total, sum(x.samples for x in rows), n, 100 * n / max(total, 1), sum(x.samples for x in rows if not x.file), no_object))
    if not n:
        return
    say('Shares below are of the %d placed samples.' % n)
    each = cycles / total if cycles else None
    by = collections.defaultdict(lambda: [0, 0.0, 0])
    for x in placed:
        k = by[kind(x.word)]
        k[0] += x.samples
        if x.runs:
            k[1] += x.runs
            k[2] += x.samples
    say('\nWhere the core stops, by kind of instruction')
    for k, (s, r, q) in sorted(by.items(), key=lambda x: -x[1][0]):
        say('  %5.1f %%  %s%s' % (100 * s / n, k, '  (%.0f runs a frame of the sampled ones, %.1f cycles each)' % (r, q * each / r) if r and each else ''))
    if each and any(x.runs for x in placed):
        wait = collections.defaultdict(lambda: [0, 0.0])
        steps = (8, 20, 60, 150)
        for x in placed:
            if kind(x.word) != 'load guest':
                continue
            c = x.samples * each / x.runs if x.runs else None
            k = 'runs not known' if c is None else next(('under %d' % s for s in steps if c < s), '%d and more' % steps[-1])
            wait[k][0] += x.samples
            wait[k][1] += x.runs or 0
        say('\nLoads from game memory by cycles each time')
        for k in ['under %d' % s for s in steps] + ['%d and more' % steps[-1], 'runs not known']:
            if k in wait:
                say('  %5.1f %%  %s%s' % (100 * wait[k][0] / n, k, '  (%.0f a frame)' % wait[k][1] if wait[k][1] else ''))
    line = {}
    for x in placed:
        q = line.setdefault((x.file, x.line), [0, 0, None, x.text, collections.Counter()])
        q[0] += x.samples
        q[4][kind(x.word)] += x.samples
        if x.samples > q[1]:
            q[1], q[2] = x.samples, x.runs
    say('\nThe dearest lines (runs and cycles: of the instruction with the most samples)')
    for (f, l), (s, m, r, t, k) in sorted(line.items(), key=lambda x: (-x[1][0], x[0]))[:top]:
        c = '  runs %5.0f  cycles %4.0f' % (r, m * each / r) if r and each else ''
        say('  %5.2f %%%s  %s:%d  [%s]  %s' % (100 * s / n, c, f, l, k.most_common(1)[0][0], t[:150]))


# ---- two builds ------------------------------------------------------------------------------------------------------
def without_addresses(words):
    """a function's words without what depends on where things lie: the targets of calls and of jumps out of it, the addresses of
    static objects (adrp), and displacements from these (a global that moved is no other work)"""
    out, page = [], set()
    for i, w in enumerate(words):
        k = kind(w)
        rn, rd = (w >> 5) & 31, w & 31
        if k in ('b', 'bl'):
            d = w & 0x3FFFFFF
            d -= (d & 0x2000000) << 1
            if k == 'bl' or not 0 <= i + d < len(words):
                w &= 0xFC000000
        elif k == 'address':
            w &= 0x9F00001F
        elif rn in page and (k == 'add' and (w >> 23) & 0x3F == 0x22 or (w >> 27) & 1 and not (w >> 25) & 1 and (w >> 28) & 3 == 3 and (w >> 24) & 1):
            w &= 0xFFC003FF
        out.append(w)
        if k == 'address' or k == 'add' and (w >> 23) & 0x3F == 0x22 and rn in page or (w & 0xFFE0FFE0) == 0xAA0003E0 and (w >> 16) & 31 in page:
            page.add(rd)
        elif not k.startswith('store') and k not in ('b', 'bl', 'b.cond', 'cbz', 'tbz', 'prefetch', 'float, vector'):
            page.discard(rd)
    return tuple(out)


def compare(a, b, helpers=None, control=None):
    """a, b: (reports, code of the NRO, sections with files) of two builds. -> {'samples': {group: (a, b)}, 'effect': .., 'error': ..,
    'control': [(function, a, b)]}: group 'same' = functions whose code is the same but for addresses, 'changed' = the rest;
    helpers: a pattern of functions that never count as control; control: of functions that do though their code differs"""
    code, where = [], []
    homes = []   # section name -> the objects that have it in the image. One object in each build: the name is enough (a function may move to another object)
    for _, _, sections in (a, b):
        h = collections.defaultdict(set)
        for at, _, name, obj in sections:
            if at:
                h[name].add(obj)
        homes.append(h)
    key = lambda name, obj: (name, '' if len(homes[0].get(name, '1')) == 1 == len(homes[1].get(name, '1')) else obj)
    for reports, nro, sections in (a, b):
        sections = [s for s in sections if s[0]]
        starts = [s[0] for s in sections]
        by = collections.defaultdict(list)
        for at, size, name, obj in sections:
            by[key(name, obj)].append((at, size))
        hit = []
        for c, _ in reports:
            h = collections.Counter()
            for pc, n in c.items():
                i = bisect.bisect_right(starts, pc) - 1
                h[key(*sections[i][2:]) if i >= 0 and pc < sections[i][0] + sections[i][1] else None] += n
            hit.append(h)
        code.append(lambda k, by=by, nro=nro: sorted(without_addresses(struct.unpack_from('<%dI' % (z // 4), nro, at)) for at, z in by[k]) if k in by else None)
        where.append(hit)
    every = {k for hit in where for h in hit for k in h}
    same = {k for k in every if k and control and re.search(control, k[0]) and code[0](k) is not None and code[1](k) is not None}
    same |= {k for k in every if k and not (helpers and re.search(helpers, k[0])) and code[0](k) is not None and code[0](k) == code[1](k)}
    split = [[(sum(n for k, n in h.items() if k in same), sum(n for k, n in h.items() if k not in same)) for h in hit] for hit in where]

    def share(x):
        s, c = sum(v[0] for v in x), sum(v[1] for v in x)
        return c / s if s else float('nan')
    (sa, ca), (sb, cb) = [(sum(v[0] for v in x), sum(v[1] for v in x)) for x in split]
    ra, rb = share(split[0]), share(split[1])
    counts = math.sqrt(sum(1 / max(n, 1) for n in (sa, ca, sb, cb)))
    scatter = 0.0
    for x, r in zip(split, (ra, rb)):  # leave out one report at a time
        if len(x) > 2 and r == r and r:
            d = [share(x[:i] + x[i + 1:]) / r - 1 for i in range(len(x))]
            m = sum(d) / len(d)
            scatter += (len(d) - 1) / len(d) * sum((v - m) ** 2 for v in d)
    total = [collections.Counter() for _ in where]
    for t, hit in zip(total, where):
        for h in hit:
            t.update(h)
    rows = lambda want: sorted(((k, total[0][k], total[1][k]) for k in every if (k in same) == want), key=lambda x: -x[1] - x[2])
    return {'samples': {'same': (sa, sb), 'changed': (ca, cb)}, 'effect': rb / ra - 1 if ra and ra == ra else float('nan'),
            'error': max(counts, math.sqrt(scatter)) * (rb / ra if ra and ra == ra else 1), 'counts': counts, 'scatter': math.sqrt(scatter),
            'control': rows(True), 'rest': rows(False)}


def report_pair(a, b, r, top, say):
    cycles = []
    for reports, _, _ in (a, b):
        y = [c for _, c in reports if c is not None]
        cycles.append(sum(y) / len(reports) if y else None)
    n = [sum(r['samples'][g][i] for g in r['samples']) for i in (0, 1)]
    say('%d and %d reports, %d and %d samples' % (len(a[0]), len(b[0]), n[0], n[1])
        + (', %.0f and %.0f cycles a frame (%+.1f %%)' % (cycles[0], cycles[1], 100 * (cycles[1] / cycles[0] - 1)) if all(cycles) else ''))
    for g, t in (('same', 'control: the same code but for addresses'), ('changed', 'changed code (everything else)')):
        x, y = r['samples'][g]
        q = 100 * (y / n[1] * cycles[1] / (x / n[0] * cycles[0]) - 1) if x and y and all(cycles) else None
        say('  %-42s %5.1f %% and %5.1f %% of the samples%s' % (t, 100 * x / n[0], 100 * y / n[1], ', %+.1f %% cycles a frame' % q if q is not None else ''))
    say('  the code\'s effect (changed against control)    %+.1f %% +- %.1f  (counts %.1f, scatter between reports %.1f; one standard deviation)'
        % (100 * r['effect'], 100 * r['error'], 100 * r['counts'], 100 * r['scatter']))
    if min(r['samples']['same']) < 0.1 * min(n):
        say('  The control holds less than a tenth of the samples: a weak one.')
    for g, t in (('control', 'The dearest functions of the control'), ('rest', 'The dearest functions of the rest')):
        say('\n' + t + ' (samples)')
        for k, x, y in r[g][:top]:
            say('  %6d %6d  %s' % (x, y, re.sub(r'^\.text\.', '', k[0])[:110] + (' (%s)' % k[1] if k[0] == '.text' else '') if k else 'outside the map'))


def finish(lines, path):
    s = '\n'.join(lines) + '\n'
    if path:
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(s)
    sys.stdout.buffer.write(s.encode('utf-8', 'replace'))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('profile', nargs='+')
    ap.add_argument('--nro', required=True)
    ap.add_argument('--map', required=True)
    ap.add_argument('--objects')
    ap.add_argument('--against', nargs='+', metavar='PROFILE_B', help='profiles of a second build: with --nro2 and --map2')
    ap.add_argument('--helpers', default=HELPERS, help='functions (a pattern) that are no control though their code is the same: how often they run is the changed code\'s doing')
    ap.add_argument('--control', help='functions (a pattern) that are control though their code differs: only where somebody has looked at the difference')
    ap.add_argument('--nro2')
    ap.add_argument('--map2')
    ap.add_argument('--thread', default='^Main')
    ap.add_argument('--from-report', type=int, default=2, help='reports of the game running that are left out at the start')
    ap.add_argument('--min-fps', type=float, default=0.0, help='only reports with more frames a second than this')
    ap.add_argument('--text')
    ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--out')
    ap.add_argument('--counts', nargs=2, metavar=('BEFORE', 'AFTER'))
    ap.add_argument('--frames', type=float)
    a = ap.parse_args()
    if a.counts and not (a.frames and a.text):
        sys.exit('--counts needs --frames (how many frames lie between the two files) and --text')
    out = []
    if a.against:
        if not (a.nro2 and a.map2):
            sys.exit('--against needs --nro2 and --map2')
        x, y = [(read_reports(p, a.thread, a.from_report, a.min_fps), read_nro(n), read_map(m, True))
                for p, n, m in ((a.profile, a.nro, a.map), (a.against, a.nro2, a.map2))]
        for p, z in ((a.profile, x), (a.against, y)):
            if not any(c for c, _ in z[0]):
                sys.exit('no sample of a thread like "%s" in %s' % (a.thread, ' '.join(p)))
        if a.control:
            out.append('control by name, not by its code: ' + a.control)
        report_pair(x, y, compare(x, y, a.helpers, a.control), a.top, out.append)
        finish(out, a.out)
        return
    if not a.objects:
        sys.exit('--objects DIR (or --against, --nro2 and --map2 for two builds)')
    samples, cycles, used = read_profiles(a.profile, a.thread, a.from_report, a.min_fps)
    if not samples:
        sys.exit('no sample of a thread like "%s" in %d report(s) of the game running' % (a.thread, used))
    objects = sorted(p for e in ('*.o', '*.obj') for p in glob.glob(os.path.join(a.objects, '**', e), recursive=True))
    if not objects:
        sys.exit('no object in ' + a.objects)
    rows, no_object = place(samples, read_nro(a.nro), read_map(a.map), objects, a.text,
                            read_counts(*a.counts) if a.counts else None, a.frames)
    out.append('%d report(s), thread "%s"%s' % (used, a.thread, ', %.0f cycles a frame' % cycles if cycles else ''))
    report(rows, no_object, samples, cycles, a.top, out.append)
    finish(out, a.out)


if __name__ == '__main__':
    main()
