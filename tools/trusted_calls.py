#!/usr/bin/env python3
"""Virtual calls that need no look (batch 10, ideas 3603x / 3604x). NOT EXACT: off unless CMake RENUT_TRUSTED_CALLS says otherwise.

A promoted call (tools/indirect_calls.py) loads the object's class table, the slot, compares it with the 32-bit address of the target the
census saw and calls that target directly. Where nothing else can stand in the slot the look is not needed: no two loads that depend
on each other, no constant, no compare, no branch, and the compiler sees one way instead of two.

This step only writes, in the running forms of the hot copies, how sure a site is:
    if (REX_PROMOTED_IS(ctr.u32, 0x<target>u))   ->   if (REX_TRUSTED_CALL(ctr.u32, 0x<target>u, 0x<function>, <site>, <level>))
and the build decides (the macro is in indirect_calls.py's block of the pch). Without RENUT_TRUSTED_CALLS it is REX_PROMOTED_IS: the
same tokens as before. Every level asks two things: the list names one target only, and the census gave it 100.00 % of the calls. Then
  1  the image, own object: the caller is a class's function and calls through the object it was given (r3 at its entry); every class
     table that holds the caller has this target at the slot;
  2  the image, any object: no class table related to the target's (one that has a function in common with it, at the same slot) has
     another function at this slot;
  3  the census alone.
What can go wrong at 1: a class's function called with an object of another class, an object that changes its class while the function
runs. At 2 also: a class that has nothing in common with the target's but its interface. At 3 also: whatever the census did not meet
(a stage, a character, a mode nobody played). The census' percentages are rounded: 1 call in 20,000 to somewhere else reads 100.00 %.
So a game uses a level only after a run of the verify build (RENUT_TRUSTED_CALLS_VERIFY) through all of it without a line in the log.

    python tools/trusted_calls.py --gen app/generated --image out/renut_image.bin --promoted app/indirect_promotions.txt [--restore] [--list]
Idempotent: what an earlier run wrote is taken back first. --restore: only that. --list: prints the sites, writes nothing.
"""
import argparse
import array
import bisect
import collections
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guest_image  # noqa: E402
import ro_constants  # noqa: E402

HEAD = re.compile(r'^[^\t/#].*\bvoid ([fo])_sub_([0-9A-F]{8})\(.*\{\s*$')
# (batch 9's idea 1141 writes how likely the one named target is around the question: the macro written here says it itself)
PROMOTED = re.compile(r'^(\t+)if \((?:__builtin_expect_with_probability\()?REX_PROMOTED_IS\(ctr\.u32, 0x([0-9A-F]{8})u\)(?:, 1, [\d.]+\))?\)(?= \[\[likely\]\] \{)')
TRUSTED = re.compile(r'REX_TRUSTED_CALL\(ctr\.u32, 0x([0-9A-F]{8})u, 0x[0-9A-F]{8}, \d+, \d\)')
SITE = re.compile(r'REX_CALL_INDIRECT_FUNC_AT(?:_COLD|_NC)?\(0x([0-9A-F]{8}), (\d+)')
LOCAL = r'(?:x|y|rex_t)_r\d+_'  # (batch 11: locals that stand for a register for a while, taken and given back whole: x_r6_ = ctx.r6; ctx.r6 = x_r6_;)
REG = r'(?:(?:ctx\.|l_)?r\d+|%s)' % LOCAL
LOAD = re.compile(r'^\t+(@)\.u64 = REX_LOAD(?:_D)?_U32\((@)\.u32(?:, (-?\d+))?\);'.replace('@', REG))
COPY = re.compile(r'^\t+(@)(?:\.[us]64)? = (@)(?:\.[us]64)?;'.replace('@', REG))
TO_CTR = re.compile(r'^\t+ctr\.u64 = (%s)\.u64;' % REG)
ANY_CTR = re.compile(r'(?<![\w.])ctr(?:\.u64)? = ')
WRITE = re.compile(r'(?<![\w.])(%s)(?:\.(?:u64|s64|u32|s32)(?= = )|(?= = %s;)|(?<=_)(?= = ))' % (REG, LOCAL))
CALL = re.compile(r'\bf_\w+\(|\w\(ctx, base\b|CALL_INDIRECT|Native\(')  # (f_rex_Name too: a function the game's list names)
SAVED = re.compile(r'r(1[4-9]|2\d|3[01])')


class Image:
    """the class tables of the image's read-only data"""

    def __init__(self, image, functions, load_base=None):
        self.ranges, self.base = ro_constants.read_only_ranges(image, load_base)
        self.words = array.array('I', image[:len(image) // 4 * 4])  # (a tuple of 4.7 million numbers takes eight times the memory)
        if sys.byteorder == 'little':
            self.words.byteswap()
        self.functions = functions
        self.where = collections.defaultdict(list)  # function -> the read-only words that hold it
        for p, q in self.ranges:
            for a in range((p + 3) & ~3, q - 3, 4):
                if self.word(a) in functions:
                    self.where[self.word(a)].append(a)
        # a table starts where the code builds an address (lis; addi / ori) of a read-only word that holds a function
        starts = sorted(a for a in self.addresses() if a % 4 == 0 and self.read_only(a) and self.word(a) in functions)
        self.end = {}
        for k, a in enumerate(starts):
            e, nx = a, starts[k + 1] if k + 1 < len(starts) else 1 << 32
            while e < nx and self.read_only(e) and self.word(e) in functions:
                e += 4
            self.end[a] = e
        self.starts = starts
        self.at = collections.defaultdict(list)  # (slot, function) -> tables
        for t, e in self.end.items():
            for x in range(t, e, 4):
                self.at[(x - t, self.word(x))].append(t)

    def word(self, a):
        return self.words[(a - self.base) >> 2]

    def read_only(self, a):
        return any(p <= a < q for p, q in self.ranges)

    def addresses(self):
        found, high = set(), {}
        lo, hi = min(self.functions), max(self.functions) + 0x4000
        for a in range(lo, min(hi, self.base + 4 * len(self.words) - 4), 4):
            x = self.word(a)
            op = x >> 26
            if op == 15 and (x >> 16) & 31 == 0:
                high[(x >> 21) & 31] = ((x & 0xFFFF) << 16, a)
            elif op in (14, 24):
                source = (x >> 16) & 31 if op == 14 else (x >> 21) & 31
                q = high.get(source)
                if q and a - q[1] < 200:
                    i = x & 0xFFFF
                    found.add((q[0] + (i - 0x10000 if op == 14 and i & 0x8000 else i)) & 0xFFFFFFFF)
        return found

    def tables_with(self, function):
        """the tables that hold the function; None when one of its words is in no known table"""
        out = []
        for x in self.where[function]:
            k = bisect.bisect_right(self.starts, x) - 1
            if k < 0 or x >= self.end[self.starts[k]]:
                return None
            out.append(self.starts[k])
        return out

    def slot(self, table, offset):
        return self.word(table + offset) if table + offset < self.end[table] else None

    def own(self, caller, offset, target):
        tables = self.tables_with(caller) if self.where[caller] else None
        return bool(tables) and {self.slot(t, offset) for t in tables} == {target}

    def never_overridden(self, offset, target):
        holders = self.at.get((offset, target))
        if not holders:
            return False
        family = set()
        for t in holders:
            for x in range(t, self.end[t], 4):
                same = self.at[(x - t, self.word(x))]
                if len(same) < 200:  # (a function in hundreds of tables, a pure-virtual stop, makes no family)
                    family.update(same)
        return all(self.slot(t, offset) in (target, None) for t in family)


def census(path):
    """{(function, site): target} of the sites the census saw go to one target only"""
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            site, _, note = line.partition('#')
            site = site.split()
            shares = re.findall(r'([\d.]+) %', note)
            if len(site) == 3 and shares and all(s == '100.00' for s in shares):
                out[site[0].upper(), int(site[1])] = site[2].upper()
    return out


def chain(lines, i, head):
    """(object, slot) of the promoted call at line i: ctr <- r <- load(table + slot) <- load(object + 0); None when it is not one"""
    r = table = None
    slot = 0
    for j in range(i - 1, max(head, i - 30), -1):
        k = lines[j]
        if r is None:
            c = TO_CTR.match(k)
            if c:
                r = c.group(1)
            elif ANY_CTR.search(k):  # (set in a way this step does not read: what stands further up is another call's)
                return None
            continue
        y = LOAD.match(k)
        if table is None:
            if y and y.group(1) == r:
                table, slot = y.group(2), int(y.group(3) or 0)
            elif r in WRITE.findall(k):
                return None
        elif y and y.group(1) == table and not int(y.group(3) or 0):
            return y.group(2), slot
        elif table in WRITE.findall(k):
            return None
    return None


def levels(lines, head, end, caller, image, one):
    """{line: (level, function, site, target)} of one running form (lines head to end)"""
    out = {}
    own, keep = {'l_r3', 'ctx.r3'}, set()
    for i in range(head + 1, end):
        line = lines[i]
        if line.startswith('loc_'):
            own = set(keep)
        c = COPY.match(line)
        was = c and c.group(2) in own
        own.difference_update(WRITE.findall(line))
        if was:
            b = c.group(1)
            own.add(b)
            # a saved register that takes the object once and is written nowhere else (but by its restore) holds it to the end
            if SAVED.fullmatch(b) and sum(1 for q in lines[head + 1:end]
                                          if re.match(r'^\t+%s(?:\.[us]\d\d)? = ' % b, q) and 'REX_LOAD' not in q) == 1:
                keep.add(b)
        m = PROMOTED.match(line)
        if CALL.search(line) and not m:
            own = set(keep)
        if not m:
            continue
        site = SITE.search(line)
        target = m.group(2)
        if line.count('REX_PROMOTED_IS(') == 1 and site and one.get((site.group(1), int(site.group(2)))) == target:
            c = chain(lines, i, head)
            level = 3
            if c and c[0] in own and image.own(int(caller, 16), c[1], int(target, 16)):
                level = 1
            elif c and image.never_overridden(c[1], int(target, 16)):
                level = 2
            out[i] = (level, site.group(1), int(site.group(2)), target)
        own = set(keep)
    return out


def functions_of(gen):
    names = set()
    for f in glob.glob(os.path.join(gen, '*.cpp')) + glob.glob(os.path.join(gen, '*.h')):
        with open(f, encoding='utf-8', errors='replace') as h:
            names.update(int(x, 16) for x in re.findall(r'\bsub_([0-9A-F]{8})\b', h.read()))
    return names


def main():
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--gen', required=True)
    a.add_argument('--image')
    a.add_argument('--promoted')
    a.add_argument('--restore', action='store_true')
    a.add_argument('--list', action='store_true')
    o = a.parse_args()
    files = sorted(glob.glob(os.path.join(o.gen, 'hot', 'n_*.h')))
    text = {}
    for p in files:
        with open(p, encoding='utf-8', newline='') as f:
            text[p] = f.read()
    plain = {p: TRUSTED.sub(r'REX_PROMOTED_IS(ctr.u32, 0x\1u)', s) if 'REX_TRUSTED_CALL(' in s else s for p, s in text.items()}
    count = collections.Counter()
    sites = {}
    if not o.restore:
        if not o.image or not o.promoted:
            a.error('--image and --promoted are needed')
        with open(glob.glob(os.path.join(o.gen, '*_pch.h'))[0], encoding='utf-8') as f:
            if 'define REX_TRUSTED_CALL(' not in f.read():
                sys.exit('ERROR (post-codegen patch): trusted_calls: the pch has no REX_TRUSTED_CALL (tools/indirect_calls.py writes it)')
        with open(o.image, 'rb') as f:
            image = Image(f.read(), functions_of(o.gen), guest_image.gen_image_base(o.gen))
        one = census(o.promoted)
        found = []
        for p in files:
            lines = plain[p].split('\n')
            n = 0
            while n < len(lines):
                m = HEAD.match(lines[n])
                if not m:
                    n += 1
                    continue
                e = n + 1
                while lines[e][:1] != '}':
                    e += 1
                if m.group(1) == 'f':
                    found += [(p, i, x) for i, x in levels(lines, n, e, m.group(2), image, one).items()]
                n = e
        # a site is one level everywhere: a member's text may show more in one copy than in another
        for p, i, (level, function, site, target) in found:
            sites[function, site, target] = max(level, sites.get((function, site, target), 0))
        by_file = collections.defaultdict(list)
        for p, i, x in found:
            by_file[p].append((i, x))
        for p, rows in by_file.items():
            lines = plain[p].split('\n')
            for i, (_, function, site, target) in rows:
                level = sites[function, site, target]
                lines[i] = PROMOTED.sub(r'\1if (REX_TRUSTED_CALL(ctr.u32, 0x\2u, 0x%s, %d, %d))' % (function, site, level), lines[i])
                count[level] += 1
            plain[p] = '\n'.join(lines)
    changed = 0
    for p in files:
        if plain[p] != text[p] and not o.list:
            with open(p, 'w', encoding='utf-8', newline='') as f:
                f.write(plain[p])
            changed += 1
    if o.list:
        for (function, site, target), level in sorted(sites.items()):
            print(function, site, target, level)
    print('trusted_calls: %s; %d files changed' % (
        'taken back' if o.restore else 'sites %s (places %s) at level 1 own object, 2 image, 3 census' % (
            ' '.join(str(sum(v == k for v in sites.values())) for k in (1, 2, 3)), ' '.join(str(count[k]) for k in (1, 2, 3))), changed),
        file=sys.stderr if o.list else sys.stdout)


if __name__ == '__main__':
    main()
