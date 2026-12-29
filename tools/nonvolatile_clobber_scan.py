#!/usr/bin/env python3
"""Functions that write a non-volatile register and never save it, for non_volatile_as_local (port 1274; the idea is
MPayne3-nx's tool of this name, maafeu, 2026-12-26).

read_before_write.py finds functions that READ a non-volatile their caller set up. The other direction is a function that
WRITES one and does not put it back: the linker's own calling conventions (LTCG) may hand a value back in r14-r31, f14-f31
or v14-v31. With non_volatile_as_local the write goes to the function's own local and the caller keeps its old value, so a
caller that reads the register after the call sees something else than on the console. Such a function (and a split piece of
one) needs `share_registers` in the generator's toml.

The peer's tool reads code generated WITHOUT the option, by its C++ text. This one reads the guest instructions in the
comments of the generated files, so any tree will do. A register counts as saved when the function stores it before its
first write of it, or calls __savegprlr_N / __savefpr_N / __savevmx_N with it in range (the helpers are found in the image
by their first words). By text order, not by paths: an over-approximation, for reading by hand. v64-v127 are left out
(non_volatile_as_local_keep has them).

    python tools/nonvolatile_clobber_scan.py [--gen app/generated] [--image out/renut_image.bin] [--all]

Lists the functions with a direct caller that reads the register after the call before writing it (the ones that matter);
--all: every function that writes one unsaved. Functions that share their registers are only counted: those marked
share_registers in app/*.toml or app/config/*.toml and, in a tree generated with the option, those whose code still
writes the register in the shared context (ctx.r29: the exceptions' funclets, split pieces the generator found itself).
"""
import argparse
import collections
import glob
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import leaf_dead_stores as lds  # noqa: E402
import reg_liveness as live  # noqa: E402

NON_VOLATILE = [(live.R(n), 'r%d' % n) for n in range(14, 32)] + [(live.F(n), 'f%d' % n) for n in range(14, 32)] + \
               [(live.V(n), 'v%d' % n) for n in range(14, 32)]
MASK = sum(bit for bit, _ in NON_VOLATILE)
CALL = re.compile(r'^0x([0-9a-fA-F]{8})$')
# The save helpers' first words (they are the same in every XEX): std r14,-152(r1); stfd f14,-144(r12); li r11,-288 and
# stvx v14,r11,r12. One entry each 4, 4 and 8 bytes.
HELPERS = ((struct.pack('>I', 0xF9C1FF68), 4, live.R), (struct.pack('>I', 0xD9CCFF70), 4, live.F),
           (struct.pack('>II', 0x3960FEE0, 0x7DCB61CE), 8, live.V))


def save_helpers(image, base):
    """address -> the registers a call of it saves."""
    out = {}
    for pattern, step, bank in HELPERS:
        at = image.find(pattern)
        while at >= 0:
            for n in range(14, 32):
                out[base + at + (n - 14) * step] = sum(bank(k) for k in range(n, 32))
            at = image.find(pattern, at + 4)
    return out


def names(mask):
    return ' '.join(name for bit, name in NON_VOLATILE if mask & bit)


def instructions(lines):
    out = []
    for line in lines:
        m = lds.COMMENT.match(line)
        if m:
            out.append((m.group(1), m.group(2).strip()))
    return out


def clobbered(code, helpers):
    """The non-volatile registers written before anything saved them."""
    saved = unsaved = 0
    for mn, operands in code:
        base = mn.rstrip('.').rstrip('+-')
        if base == 'bl':
            m = CALL.match(operands)
            saved |= helpers.get(int(m.group(1), 16), 0) & ~unsaved if m else 0
            continue
        if base in ('stw', 'std', 'stfd', 'stmw') or base.startswith('stv'):
            first = live.regs(operands.split(',')[0]) & MASK
            if base == 'stmw' and first:
                n = first.bit_length() - 1
                first = sum(live.R(k) for k in range(max(n, 14), 32))
            saved |= first & ~unsaved
            continue
        unsaved |= live.defuse(mn, operands)[0] & MASK & ~saved
    return unsaved


def read_after(code, i, mask):
    """The registers of mask that the text after instruction i reads before it writes them."""
    seen = 0
    for mn, operands in code[i + 1:]:
        if not mask:
            break
        written, used = live.defuse(mn, operands)
        if used == live.ALL:  # a form the tables do not know: only its own operands
            used = live.regs(operands)
        seen |= used & mask
        mask &= ~(used | written)
    return seen


def shared(folders):
    out = set()
    for folder in folders:
        for path in glob.glob(os.path.join(folder, '*.toml')):
            for line in open(path, encoding='utf-8'):
                if re.search(r'share_registers\s*=\s*true', line.split('#')[0]):
                    out |= set(int(m, 16) for m in re.findall(r'0x([0-9A-Fa-f]{8})', line.split('#')[0]))
    return out


def with_option(bodies):
    """Whether the tree keeps non-volatile registers in locals."""
    return any('\tPPCRegister r31{};' in lines for _, lines in bodies.values())


def shares(lines, mask):
    """Whether the function reaches every one of these registers through the context."""
    text = '\n'.join(line for line in lines if not line.startswith('\t//'))
    return all(re.search(r'\bctx\.%s\.' % name, text) for bit, name in NON_VOLATILE if mask & bit)


def scan(bodies, helpers, marked):
    """[(address, written unsaved, {caller: read after the call})], and how many marked functions write one."""
    code = {a: instructions(lines) for a, (_, lines) in bodies.items()}
    unsaved = {a: clobbered(c, helpers) for a, c in code.items() if a not in helpers}
    unsaved = {a: mask for a, mask in unsaved.items() if mask}
    if with_option(bodies):
        marked = marked | {a for a, mask in unsaved.items() if shares(bodies[a][1], mask)}
    readers = collections.defaultdict(dict)
    for caller, c in code.items():
        for i, (mn, operands) in enumerate(c):
            m = CALL.match(operands) if mn.rstrip('+-') == 'bl' else None
            mask = unsaved.get(int(m.group(1), 16), 0) if m else 0
            seen = read_after(c, i, mask) if mask else 0
            if seen:
                callee = int(m.group(1), 16)
                readers[callee][caller] = readers[callee].get(caller, 0) | seen
    rows = [(a, unsaved[a], readers.get(a, {})) for a in sorted(unsaved) if a not in marked]
    return rows, sum(a in marked for a in unsaved)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--gen', default=os.path.join(ROOT, 'app', 'generated'))
    ap.add_argument('--image', default=os.path.join(ROOT, 'out', 'renut_image.bin'))
    ap.add_argument('--base', default='82000000', type=lambda s: int(s, 16), help='load address of the image dump (hex)')
    ap.add_argument('--all', action='store_true')
    a = ap.parse_args()
    helpers = save_helpers(open(a.image, 'rb').read(), a.base)
    if not helpers:
        sys.exit('nonvolatile_clobber_scan: no save helpers in %s: every saved register would be listed' % a.image)
    bodies = lds.functions(a.gen)
    if not bodies:
        sys.exit('nonvolatile_clobber_scan: no generated functions in %s' % a.gen)
    rows, marked = scan(bodies, helpers, shared((os.path.join(ROOT, 'app'), os.path.join(ROOT, 'app', 'config'))))
    matter = [r for r in rows if r[2]]
    for address, mask, readers in rows if a.all else matter:
        print('sub_%08X writes %s unsaved' % (address, names(mask)))
        for caller, seen in sorted(readers.items())[:8]:
            print('    sub_%08X reads %s after the call' % (caller, names(seen)))
    print('nonvolatile_clobber_scan: %d functions, %d write a non-volatile they do not save (%d more share their '
          'registers), %d with a caller that reads it' % (len(bodies), len(rows), marked, len(matter)), file=sys.stderr)


if __name__ == '__main__':
    main()
