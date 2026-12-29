#!/usr/bin/env python3
"""Port 1561 (memory round 3, 2026-12-27): a console profile carried over to a newer build's machine code, so that tools/hot_data.py can make
app/config/hot_data.txt for today's names before that build has a profile of its own.

The list names variables. A round that renames or splits the runtime's functions renames their switches and counters too: on 27 December 213 of
the 713 listed names were not in the build any more, and 21 % of the list's samples with them. A profile's samples are addresses of the old
build. Here each sampled function is looked up in the new build by its name (all its clones), the two pieces of machine code are laid side by
side (registers and addresses left out, so that another allocation still matches), and a sample goes to the instruction that matches its own, or
to the nearest one that does. What has no counterpart is left out and counted. The result is carried over, not measured: good enough to say which
variables the busy code reads, not how often. Give the build a console run and make the list from that when there is one.

    python tools/hot_data_carry.py --old-elf OLD.elf --old-map OLD.map|OLD.nm --log rex_profile.log --elf NEW.stripped.elf --map NEW.map --pkl carried.pkl --nm new.nm
    python tools/hot_data.py --elf NEW.stripped.elf --map NEW.map --nm new.nm --pkl carried.pkl --keep app/config/hot_data.txt --out app/config/hot_data.txt

(a map with -ffunction-sections names every function; an 'nm -S' listing does for the old build)
"""
import argparse
import bisect
import collections
import difflib
import os
import pickle
import re
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hot_data  # noqa: E402

TEXT = re.compile(r'^ \.text\.(\S+)(?:\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+\S.*)?$')
GUEST = re.compile(r'sub_[0-9A-F]{8}')  # the game's own functions: what they read of the runtime's is a handful, and they are most of the code
NEAR = 24  # instructions: farther from any that matches, a sample is left out


def functions(path):
    """Sorted [(address, size, mangled name)] of a link map's .text.* sections, or of an 'nm -S' listing."""
    out, name, is_map = [], None, False
    for l in open(path, encoding='utf-8', errors='replace'):
        l = l.rstrip('\r\n')
        m = TEXT.match(l)
        if m:
            is_map, name = True, m.group(1)
            if m.group(2):
                out.append((int(m.group(2), 16), int(m.group(3), 16), name))
                name = None
            continue
        if name:
            m = hot_data.CONT.match(l)
            if m:
                out.append((int(m.group(1), 16), int(m.group(2), 16), name))
            name = None
    if not is_map:
        out = hot_data.functions(path)
    return sorted((a, n, s) for a, n, s in out if a and n > 4)


def stem(name):
    """A function's name without its section's hot / unlikely part and without what tells clones apart."""
    return re.sub(r'(\.(constprop|isra|part|cold|lto_priv)(\.\d+)?)+$', '', re.sub(r'^(hot|unlikely|startup|exit)\.', '', name))


def signatureless(names, cxxfilt):
    """{mangled: the demangled name up to its arguments}: a changed argument list is the same function here."""
    names = sorted(set(names))
    p = subprocess.run([cxxfilt], input='\n'.join(names), capture_output=True, text=True, errors='replace').stdout.split('\n')
    return {n: re.sub(r'\(.*$', '', d.replace('(anonymous namespace)', '{anon}').strip()) for n, d in zip(names, p)}


class Elf:
    """A program's machine words by address (its loaded segments)."""

    def __init__(self, path):
        self.f = open(path, 'rb')
        h = self.f.read(64)
        if h[:5] != b'\x7fELF\x02':
            sys.exit('hot_data_carry: %s is no 64-bit ELF' % path)
        at, n = struct.unpack_from('<Q', h, 32)[0], struct.unpack_from('<H', h, 56)[0]
        self.f.seek(at)
        rows = [struct.unpack('<IIQQQQQQ', self.f.read(56)) for _ in range(n)]
        self.load = [(r[3], r[3] + r[5], r[2]) for r in rows if r[0] == 1]

    def words(self, a, n):
        for lo, hi, off in self.load:
            if lo <= a and a + n <= hi:
                self.f.seek(off + a - lo)
                return struct.unpack('<%dI' % (n // 4), self.f.read(n & ~3))
        return ()


def shape(w):
    """An A64 instruction without its registers, addresses and targets."""
    if w & 0x1F000000 == 0x10000000:                     # adr, adrp
        return w & 0x9F000000
    if w & 0x7C000000 == 0x14000000:                     # b, bl
        return w & 0xFC000000
    if w & 0xFF000000 == 0x54000000:                     # b.cond
        return w & 0xFF00001F
    if w & 0x7C000000 == 0x34000000:                     # cbz, cbnz, tbz, tbnz
        return w & 0x7F000000
    group = w >> 25 & 15
    if group in (8, 9, 11, 13) and w >> 23 & 0x3F == 0x26:
        return w & 0xFFC00000                            # movz, movn, movk: often a part of an address
    if group & 7 == 5 or group & 7 == 7 or w & 0x3B200C00 == 0x38200800:
        return w & ~0x1F03FF                             # three registers: arithmetic, floating point, [x, x]
    if w & 0x3A000000 == 0x28000000:
        return w & ~0x7FFF                               # ldp, stp
    return w & ~0x3FF


def shapes(words):
    """Those of a function's words; the distance from a page that adrp just made is part of an address too."""
    out, page = [], set()
    for w in words:
        s = shape(w)
        if w >> 5 & 31 in page and (w & 0x7FC00000 == 0x11000000 or w & 0x3B000000 == 0x39000000):  # add x, page, #n; ldr / str [page, #n]
            s &= ~0x3FFC00
        out.append(s)
        if w & 0x9F000000 == 0x90000000:
            page.add(w & 31)
        elif w & 0x7C000000 != 0x14000000 and w & 0x3B400000 != 0x39000000:  # (neither a branch nor a store: it writes its first register)
            page.discard(w & 31)
    return out


def carry(samples, old, new):
    """samples {pc: n} of one function onto the new code. old, new: [(pc, shape)]. Returns ({new pc: n}, samples left out)."""
    A, B = [s for _, s in old], [s for _, s in new]
    if A == B:  # (most of the game's code)
        pairs = {k: k for k in range(len(A))}
    else:
        pairs = {}  # (two very long ones: without the shapes that stand everywhere, or it takes minutes)
        for x, y, n in difflib.SequenceMatcher(None, A, B, autojunk=len(A) * len(B) > 1 << 28).get_matching_blocks():
            for k in range(n):
                pairs[x + k] = y + k
    at, known, out, lost = {p: k for k, (p, _) in enumerate(old)}, sorted(pairs), collections.Counter(), 0
    for p, n in samples.items():
        k = at.get(p)
        if k is None or not known:
            lost += n
            continue
        j = bisect.bisect_left(known, k)
        q = min(known[max(0, j - 1):j + 1], key=lambda z: abs(z - k))
        if abs(q - k) > NEAR:
            lost += n
        else:
            out[new[pairs[q]][0]] += n
    return out, lost


def main():
    ap = argparse.ArgumentParser()
    for x in ('old-elf', 'old-map', 'elf', 'map', 'pkl', 'nm'):
        ap.add_argument('--' + x, required=True)
    ap.add_argument('--log', action='append', required=True)
    ap.add_argument('--bin', default=os.environ.get('DEVKITA64_BIN', 'C:/devkitPro/devkitA64/bin/aarch64-none-elf-'))
    a = ap.parse_args()
    cxxfilt = a.bin + 'c++filt'
    F, G = functions(a.old_map), functions(a.map)
    if not F or not G:
        sys.exit('hot_data_carry: no functions in %s' % (a.old_map if not F else a.map))
    with open(a.nm, 'w', encoding='utf-8', newline='\n') as f:
        f.writelines('%016x %016x T %s\n' % x for x in G)
    starts = [x[0] for x in F]
    per = collections.defaultdict(lambda: collections.defaultdict(collections.Counter))  # old function -> thread -> pc -> samples
    total, outside = collections.Counter(), collections.Counter()
    for thread, pcs in hot_data.samples(a.log).items():
        g = hot_data.group_of(thread)
        for p, n in pcs.items():
            k = bisect.bisect_right(starts, p) - 1
            total[g] += n
            if k >= 0 and p < F[k][0] + F[k][1]:
                if GUEST.search(F[k][2]):
                    total[g] -= n
                else:
                    per[k][g][p] += n
            else:
                outside[g] += n
    names = signatureless([stem(F[k][2]) for k in per] + [stem(x[2]) for x in G], cxxfilt)
    where = collections.defaultdict(list)
    for x in G:
        where[names[stem(x[2])]].append(x)
    here = {k: where.get(names[stem(F[k][2])], []) for k in per}
    old, new = Elf(a.old_elf), Elf(a.elf)
    code = lambda elf, x: [(x[0] + 4 * i, s) for i, s in enumerate(shapes(elf.words(x[0], x[1])))]
    out, lost, gone = collections.defaultdict(collections.Counter), collections.Counter(), collections.Counter()
    for k in per:
        A, B = code(old, F[k]) if here[k] else [], [q for x in here[k] for q in code(new, x)]
        for g, pcs in per[k].items():
            if not A or not B:
                gone[g] += sum(pcs.values())
                continue
            c, n = carry(pcs, A, B)
            out[g].update(c)
            lost[g] += n
    with open(a.pkl, 'wb') as f:
        pickle.dump({g: dict(c) for g, c in out.items()}, f)
    for g, n in total.most_common():
        print('hot_data_carry: %-26s %6d samples in the runtime: carried %6d, their function gone %5d, no place in it %5d, no function %d' % (
            g, n, sum(out[g].values()), gone[g], lost[g], outside[g]))


if __name__ == '__main__':
    main()
