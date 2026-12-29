#!/usr/bin/env python3
"""Port 1207 (fh1-nx, KazekiKitten, its tools/uam_hazards.py, 2026-12-26): does a compiled shader wait for every result?
Reads the Maxwell control codes of DKSH files over every path of the program:

  fixed               a result of a fixed latency (6 clocks, a predicate 13) read before its stalls have passed
  raw / waw           a result of a variable latency (a texture, an interpolant, a conversion, a special function...) read or
                      written over before its barrier is waited for
  war                 a source of such an instruction written over before its read barrier is waited for
  no write barrier    such a result without a barrier at all
  barrier not active  a barrier set with a stall under 2 and waited for by the very next instruction
  txq level rz        a texture-size query with its level in RZ: wrong sizes on fh1-nx's console (2026-12-24), a black
                      world, while every other check passed

The emulator has no latencies and the IR comparison (tools/nvir_equiv.py) sees no control codes, so neither finds these.
Of a full texture instruction's register tuples only the first source register is checked. Beside fh1-nx's: compute shaders
(no program header before the code), the bindless and gathered texture forms, SHFL, FSWZADD, integer multiplies, the geometry
stage's and the local memory's instructions; an opcode that is not in the table is counted and its results are left alone.

    python tools/uam_hazards.py shader.dksh ...        (exit 1: hazards)
    (module) check(dksh bytes) -> ([(slot, kind, register, more)], instructions no path reaches, instructions, unknown)
"""
import functools
import struct
import sys

COMPUTE = 5  # DkshProgramHeader type (source/dksh.h)

# (mask, value, name) of an instruction's top 16 bits; the entry with the most mask bits that fits is it. '.c': a source in a
# constant buffer, '.i' an immediate, '.rc' the third source in the constant buffer.
TABLE = []


def _add(mask, value, name):
    TABLE.append((mask, value, name))


# opcodes with a register, a constant-buffer and an immediate form
for _low, _name in ((0x00, 'BFE'), (0x08, 'POPC'), (0x10, 'IADD'), (0x18, 'ISCADD'), (0x20, 'IMNMX'), (0x28, 'SHR'),
                    (0x30, 'BFIND'), (0x38, 'IMUL'), (0x40, 'LOP'), (0x48, 'SHL'), (0x50, 'DMNMX'), (0x58, 'FADD'),
                    (0x60, 'FMNMX'), (0x68, 'FMUL'), (0x70, 'DADD'), (0x80, 'DMUL'), (0x90, 'RRO'), (0x98, 'MOV'),
                    (0xa0, 'SEL'), (0xa8, 'F2F'), (0xb0, 'F2I'), (0xb8, 'I2F'), (0xe0, 'I2I')):
    _add(0xfff8, 0x5c00 | _low, _name)
    _add(0xfff8, 0x4c00 | _low, _name + '.c')
    _add(0xfef8, 0x3800 | _low, _name + '.i')
for _mask, _value, _name in (
        (0xff80, 0x5980, 'FFMA'), (0xff80, 0x4980, 'FFMA.c'), (0xff80, 0x5180, 'FFMA.rc'), (0xfe80, 0x3280, 'FFMA.i'),
        (0xff00, 0x5800, 'FSET'), (0xff00, 0x4800, 'FSET.c'), (0xfe00, 0x3000, 'FSET.i'),
        (0xfff0, 0x5bb0, 'FSETP'), (0xfff0, 0x4bb0, 'FSETP.c'), (0xfef0, 0x36b0, 'FSETP.i'),
        (0xffe0, 0x5b60, 'ISETP'), (0xffe0, 0x4b60, 'ISETP.c'), (0xfee0, 0x3660, 'ISETP.i'),
        (0xfff0, 0x5b50, 'ISET'), (0xfff0, 0x4b50, 'ISET.c'), (0xfef0, 0x3650, 'ISET.i'),
        (0xfff0, 0x5ba0, 'FCMP'), (0xfff0, 0x4ba0, 'FCMP.c'), (0xfff0, 0x53a0, 'FCMP.rc'), (0xfef0, 0x36a0, 'FCMP.i'),
        (0xfff0, 0x5b40, 'ICMP'), (0xfff0, 0x4b40, 'ICMP.c'), (0xfff0, 0x5340, 'ICMP.rc'), (0xfef0, 0x3640, 'ICMP.i'),
        (0xfff8, 0x5bc0, 'PRMT'), (0xfff8, 0x4bc0, 'PRMT.c'), (0xfff8, 0x53c0, 'PRMT.rc'), (0xfef8, 0x36c0, 'PRMT.i'),
        (0xffc0, 0x5b00, 'XMAD'), (0xfe00, 0x4e00, 'XMAD.c'), (0xff00, 0x5100, 'XMAD.rc'), (0xfec0, 0x3600, 'XMAD.i'),
        (0xfffc, 0x5cc0, 'IADD3'), (0xfff8, 0x5cc0, 'IADD3'), (0xfff0, 0x4cc0, 'IADD3.c'), (0xfef0, 0x38c0, 'IADD3.i'),
        (0xfff8, 0x5bf0, 'BFI'), (0xfff8, 0x4bf0, 'BFI.c'), (0xfff8, 0x53f0, 'BFI.rc'), (0xfef8, 0x36f0, 'BFI.i'),
        (0xfff8, 0x5be0, 'LOP3'), (0xfe00, 0x3c00, 'LOP3.i'), (0xfe00, 0x0200, 'LOP3.c'),
        (0xfff8, 0x5cf8, 'SHF'), (0xfef8, 0x38f8, 'SHF.i'),
        (0xff80, 0x5a00, 'IMAD'), (0xff80, 0x4a00, 'IMAD.c'), (0xff80, 0x5200, 'IMAD.rc'), (0xfe80, 0x3400, 'IMAD.i'),
        (0xf000, 0x0000, 'MOV32I'), (0xfc00, 0x0400, 'LOP32I'), (0xfe00, 0x1c00, 'IADD32I'), (0xff00, 0x0800, 'FADD32I'),
        (0xff00, 0x1e00, 'FMUL32I'), (0xff00, 0x1f00, 'IMUL32I'), (0xfc00, 0x0c00, 'FFMA32I'),
        (0xfff8, 0x5080, 'MUFU'), (0xfff8, 0x5088, 'PSET'), (0xfff8, 0x5090, 'PSETP'), (0xffff, 0x50b0, 'NOP'), (0xfff8, 0x50c8, 'CS2R'),
        (0xfff8, 0x50f8, 'FSWZADD'), (0xfff8, 0xf0c8, 'S2R'),
        (0xfff8, 0x5d00, 'HFMA2'), (0xfff8, 0x5d08, 'HMUL2'), (0xfff8, 0x5d10, 'HADD2'), (0xfff8, 0x5d18, 'HSET2'),
        (0xfff8, 0xef10, 'SHFL'), (0xfff8, 0xef90, 'LDC'), (0xfff8, 0xef40, 'LDL'), (0xfff8, 0xef48, 'LDS'),
        (0xfff8, 0xef50, 'STL'), (0xfff8, 0xef58, 'STS'), (0xfff8, 0xeed0, 'LDG'), (0xfff8, 0xeed8, 'STG'),
        (0xfff8, 0xefa0, 'AL2P'), (0xfff8, 0xefd0, 'ISBERD'), (0xfff8, 0xefd8, 'ALD'), (0xfff8, 0xefe8, 'PIXLD'),
        (0xfff8, 0xeff0, 'AST'), (0xff00, 0xe000, 'IPA'), (0xfff0, 0xfbe0, 'OUT'), (0xfef0, 0xf6e0, 'OUT.i'),
        (0xfff0, 0xebe0, 'OUT.c'),
        (0xfff0, 0xe240, 'BRA'), (0xfff0, 0xe270, 'PRET'), (0xfff0, 0xe290, 'SSY'), (0xfff0, 0xe2a0, 'PBK'),
        (0xfff0, 0xe2b0, 'PCNT'), (0xfff0, 0xe300, 'EXIT'), (0xfff0, 0xe320, 'RET'), (0xfff0, 0xe330, 'KIL'),
        (0xfff0, 0xe340, 'BRK'), (0xfff0, 0xe350, 'CONT'), (0xfff8, 0xf0f8, 'SYNC'), (0xfff8, 0xf0a8, 'BAR'),
        (0xfff8, 0xef98, 'MEMBAR'),
        (0xff00, 0xd000, 'TLDS16'), (0xff00, 0xd200, 'TLDS'), (0xff00, 0xda00, 'TLDS'), (0xff00, 0xd800, 'TEXS'),
        (0xff00, 0xdf00, 'TLD4S'), (0xfff8, 0xdf48, 'TXQ'), (0xfff8, 0xdf50, 'TXQ'), (0xfff8, 0xdf58, 'TMML'),
        (0xfff8, 0xdf60, 'TMML'), (0xf800, 0xc000, 'TEX'), (0xff38, 0xdeb8, 'TEX'), (0xff00, 0xdc00, 'TLD'),
        (0xff38, 0xdd38, 'TLD'), (0xfc00, 0xc800, 'TLD4'), (0xfff8, 0xdef8, 'TLD4'), (0xff78, 0xde38, 'TXD'),
        (0xff78, 0xde78, 'TXD')):
    _add(_mask, _value, _name)

FULL_TEXTURES = {'TEX', 'TLD', 'TLD4', 'TXD', 'TXQ', 'TMML'}
SHORT_TEXTURES = {'TEXS', 'TLDS', 'TLDS16', 'TLD4S'}
# results that come through a barrier (TargetGM107::isBarrierRequired)
VARIABLE = FULL_TEXTURES | SHORT_TEXTURES | {
    'IPA', 'MUFU', 'F2F', 'F2I', 'I2F', 'I2I', 'POPC', 'BFIND', 'IMUL', 'IMUL32I', 'IMAD', 'LDC', 'LDL', 'LDS', 'LDG',
    'ALD', 'AL2P', 'ISBERD', 'PIXLD', 'OUT', 'SHFL', 'S2R'}
NO_REGISTERS = {'NOP', 'EXIT', 'RET', 'BRA', 'PRET', 'SSY', 'PBK', 'PCNT', 'BRK', 'CONT', 'SYNC', 'KIL', 'BAR', 'MEMBAR'}
NO_GUARD = {'SSY', 'PBK', 'PCNT', 'PRET'}  # encoded without one: its bits are 0, not the predicate 0
JOINS = {'SYNC', 'BRK', 'CONT'}


@functools.lru_cache(None)
def name(high):
    """The name of an opcode's top 16 bits, or None."""
    best = None
    for mask, value, text in TABLE:
        if high & mask == value and (best is None or bin(mask).count('1') > best[0]):
            best = (bin(mask).count('1'), text)
    return best[1] if best else None


def instructions(dksh):
    """[(the instruction's 64 bits, its 21 control bits)] up to the closing branch to itself."""
    if dksh[:4] != b'DKSH':
        raise ValueError('no DKSH')
    control, programs = struct.unpack_from('<I', dksh, 8)[0], struct.unpack_from('<I', dksh, 16)[0]
    kind, entry = struct.unpack_from('<2I', dksh, programs)
    code = dksh[control + entry + (0 if kind == COMPUTE else 0x50):]  # (a graphics program: its header first)
    out = []
    for at in range(0, len(code) - 31, 32):
        codes, *words = struct.unpack_from('<4Q', code, at)
        for i, w in enumerate(words):
            if (w >> 48) & 0xfff0 == 0xe240 and (w >> 20) & 0xffffff in (0xfffff8, 0xfffff0):
                return out
            out.append((w, (codes >> (21 * i)) & 0x1fffff))
    raise ValueError('the code has no end')


def operands(w):
    """(registers written, read, predicates written, read, name without its form, known)."""
    high = w >> 48
    full = name(high)
    base = (full or '').split('.')[0]
    d, a, b, c = w & 255, (w >> 8) & 255, (w >> 20) & 255, (w >> 39) & 255
    guard = 7 if base in NO_GUARD else (w >> 16) & 7
    wr, rd, pw, pr = [], [], [], [guard]
    known = full is not None

    def done():
        return ([r for r in wr if r != 255], [r for r in rd if r != 255], [p for p in pw if p != 7],
                [p for p in pr if p != 7], base, known)

    if not known or base in NO_REGISTERS:
        return done()
    if base in ('PSETP', 'PSET'):  # (PSET: a predicate as a register's word, uam's mov)
        if base == 'PSET':
            wr.append(d)
        else:
            pw += [(w >> 3) & 7, w & 7]
        pr += [(w >> 39) & 7, (w >> 12) & 7, (w >> 29) & 7]
        return done()
    if base in ('FSETP', 'ISETP'):
        pw += [(w >> 3) & 7, w & 7]
        pr.append((w >> 39) & 7)
        rd += [a] + ([b] if high >> 12 == 5 else [])
        return done()
    if base in ('AST', 'STL', 'STS', 'STG'):
        if base == 'AST':
            count = ((w >> 47) & 3) + 1
        else:
            count = {5: 2, 6: 4}.get(high & 7, 1)
        rd += ([d + k for k in range(count)] if d != 255 else []) + [a]
        return done()
    if base in ('LDG', 'LDL', 'LDS', 'LDC', 'ALD'):
        count = ((w >> 47) & 3) + 1 if base == 'ALD' else {5: 2, 6: 4}.get(high & 7, 1)
        wr += [d + k for k in range(count)] if d != 255 else []
        rd += [a] + ([a + 1] if base == 'LDG' and a != 255 and (w >> 45) & 1 else [])
        return done()
    if base in SHORT_TEXTURES:
        d2 = (w >> 28) & 255
        two, mask, half = d2 != 255, (w >> 50) & 7, not (w >> 59) & 1
        if half or base == 'TLD4S':  # two halves a register
            wr += [d] + ([d2] if two else [])
        else:
            wr += [d] + ([d + 1] if (two or mask >= 4) and d != 255 else [])
            wr += ([d2] + ([d2 + 1] if mask == 4 else [])) if two else []
        rd += [a, b]
        return done()
    if base in FULL_TEXTURES:
        wr += [d + k for k in range(bin((w >> 31) & 15).count('1'))] if d != 255 else []
        rd += [a] + ([b] if base != 'TXQ' else [])
        return done()
    wr.append(d)
    if base in ('S2R', 'CS2R', 'MOV32I'):
        return done()
    if base == 'IPA':
        rd += [a, b, c]
        return done()
    if base in ('MUFU', 'AL2P', 'ISBERD', 'PIXLD'):
        rd.append(a)
        return done()
    if base == 'SHFL':
        rd += [a] + ([b] if not (w >> 28) & 1 else []) + ([c] if not (w >> 29) & 1 else [])
        pw.append((w >> 48) & 7)
        return done()
    if base == 'OUT':
        rd += [a] + ([b] if full == 'OUT' else [])
        return done()
    if base.endswith('32I'):
        rd += [a] + ([d] if base == 'FFMA32I' else [])
        return done()
    if base in ('F2F', 'F2I', 'I2F', 'I2I', 'POPC', 'BFIND', 'RRO', 'MOV'):
        rd += [b] if high >> 8 == 0x5c else []
        return done()
    rd.append(a)
    if full.endswith('.rc'):
        rd.append(c)
    else:
        if high >> 12 == 5:
            rd.append(b)
        if base in ('FFMA', 'IMAD', 'XMAD', 'PRMT', 'ICMP', 'FCMP', 'BFI', 'LOP3', 'IADD3', 'HFMA2'):
            rd.append(c)
    if base in ('FSET', 'ISET', 'SEL', 'FMNMX', 'IMNMX'):
        pr.append((w >> 39) & 7)
    return done()


def check(dksh):
    code = instructions(dksh)
    count = len(code)
    ops = [operands(w) for w, _ in code]
    address = [32 * (i // 3) + 8 * (i % 3 + 1) for i in range(count)]  # (each three after a word of control codes)
    slot_at = {a: i for i, a in enumerate(address)}

    def target(i):
        offset = (code[i][0] >> 20) & 0xffffff
        offset -= (offset & 0x800000) << 1
        t = address[i] + 8 + offset
        return slot_at.get(t if t % 32 else t + 8)

    joins = [target(i) for i in range(count) if ops[i][4] in ('SSY', 'PBK', 'PCNT')]
    after = []
    for i, (w, _) in enumerate(code):
        op, conditional, to = ops[i][4], (w >> 16) & 15 != 7, [i + 1]
        if op == 'BRA':
            to = [target(i)] + ([i + 1] if conditional else [])
        elif op in JOINS:  # to any target of a SSY, PBK or PCNT
            to = joins + ([i + 1] if conditional else [])
        elif op in ('EXIT', 'RET') and not conditional:
            to = []
        after.append([t for t in to if t is not None and t < count])
    guards = [(w >> 16) & 15 for w, _ in code]
    written_under = {}

    def other_arm(register, i):  # the other arm of a flattened if never runs with this one
        g = written_under.get(register)
        return g is not None and g != 7 and guards[i] == g ^ 8

    # a slot's state: {register: clocks left}, {barrier: registers being written}, {barrier: registers being read}
    found, states, work = [], [None] * count, [0]
    if count:
        states[0] = ({}, {}, {})
    while work and count:
        i = work.pop()
        fixed, writing, reading = (dict(s) for s in states[i])
        codes = code[i][1]
        wr, rd, pw, pr, op, known = ops[i]
        stall, write_bar, read_bar, wait = codes & 15, (codes >> 5) & 7, (codes >> 8) & 7, (codes >> 11) & 63
        if op == 'TXQ' and (code[i][0] >> 8) & 255 == 255:
            found.append((i, 'txq level rz', ('r', 255), 0))
        for k in range(6):
            if wait >> k & 1:
                writing.pop(k, None)
                reading.pop(k, None)
        writes = [('r', r) for r in wr] + [('p', p) for p in pw]
        reads = [('r', r) for r in rd] + [('p', p) for p in pr]
        for r in reads:
            if fixed.get(r, 0) > 0 and not other_arm(r, i):
                found.append((i, 'fixed', r, fixed[r]))
            found += [(i, 'raw', r, k) for k, held in writing.items() if r in held]
        for r in writes:
            found += [(i, 'waw', r, k) for k, held in writing.items() if r in held]
            found += [(i, 'war', r, k) for k, held in reading.items() if r in held]
        if op in VARIABLE:
            if writes and write_bar == 7:
                found.append((i, 'no write barrier', writes[0], op))
            elif writes:
                writing[write_bar] = writing.get(write_bar, frozenset()) | frozenset(writes)
            if read_bar != 7:
                reading[read_bar] = reading.get(read_bar, frozenset()) | (frozenset(reads) - frozenset(writes))
            for r in writes:
                fixed.pop(r, None)
        else:
            if read_bar != 7:  # (stores)
                reading[read_bar] = reading.get(read_bar, frozenset()) | frozenset(reads)
            for r in writes:
                fixed[r] = 13 if r[0] == 'p' else 6
                written_under[r] = guards[i]
        if known and stall < 2 and i + 1 < count and any(
                q != 7 and (code[i + 1][1] >> 11) & 63 & (1 << q) for q in (write_bar, read_bar)):
            found.append((i, 'barrier not active', op, stall))
        passed = stall or 1
        fixed = {r: left - passed for r, left in fixed.items() if left > passed}
        for t in after[i]:
            if states[t] is None:
                states[t] = (fixed, writing, reading)
                work.append(t)
                continue
            merged = tuple(dict(s) for s in states[t])
            for r, left in fixed.items():
                merged[0][r] = max(merged[0].get(r, 0), left)
            for into, more in ((merged[1], writing), (merged[2], reading)):
                for k, held in more.items():
                    into[k] = into.get(k, frozenset()) | held
            if merged != states[t]:
                states[t] = merged
                work.append(t)
    return sorted(set(found), key=str), sum(s is None for s in states), count, sum(not o[5] for o in ops)


def main():
    bad = unknown = 0
    for path in sys.argv[1:]:
        with open(path, 'rb') as f:
            found, _, _, strange = check(f.read())
        unknown += strange
        for slot, kind, register, more in found:
            print(path, 'instruction', slot, kind, register, more)
        bad += len(found)
    print(len(sys.argv) - 1, 'shaders,', bad, 'hazards,', unknown, 'instructions unknown to the table')
    return bad != 0


if __name__ == '__main__':
    sys.exit(main())
