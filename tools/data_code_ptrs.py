#!/usr/bin/env python3
"""Functions code generation merged into the one before them, found through the data that points at them (port 1274, from
MPayne3-nx, maafeu, 2026-12-26).

Max Payne 3's first run stopped in _cinit: "Call to invalid or unregistered function at guest address 0x83081DE8", a static
initializer of 8 words right after its neighbour's tail `b`, which code generation had run into that neighbour. This lists
every aligned word of the data that points into .text at an address no translated function starts at and that follows an
unconditional `b`, a `blr` or a `bctr`: entries of the C++ initializer table, vtables' thunks and member functions. Some
are no functions, and are shown last: jump tables' case labels ("table": the words beside it point into the same function),
the SEH scope tables' __except targets ("scope": begin, end, filter, target) and the C++ exceptions' maps of addresses to
states ("states"); coincidences stay. Only sections that hold no code are read. Read each (tools/ppc_dis.py) before registering it in
app/config/renut_funcs.toml. tools/built_ptr_scan.py (port 191) does the same for addresses built in code.

    python tools/data_code_ptrs.py [--image out/renut_image.bin] [--gen app/generated] [--base 82000000]

The arguments are built_ptr_scan.py's. Reads only; one line per candidate, the counts go to stderr.
"""
import argparse
import bisect
import collections
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from built_ptr_scan import gen_file, sections  # noqa: E402


def ends_flow(word):
    return (word >> 26 == 18 and not word & 1) or word in (0x4E800020, 0x4E800420)  # b / ba, blr, bctr


def candidates(image, base, text, skip, registered):
    """{target: [the data words that hold it]} and {target: 'table', 'scope' or 'states'}. text and skip: (offset, size)."""
    lo, hi = base + text[0], base + text[0] + text[1]
    starts = sorted(registered)
    count = len(image) // 4
    words = struct.unpack('>%dI' % count, image[:count * 4])
    outside = [(text[0] // 4, (text[0] + text[1] + 3) // 4)] + [(o // 4, (o + s + 3) // 4) for o, s in skip]

    def owner(address):
        return bisect.bisect_right(starts, address) - 1

    hits, known = collections.defaultdict(list), {}

    def same(word, target):
        return lo <= word < hi and not word & 3 and owner(word) == owner(target)

    i = 0
    while i < count:
        jump = next((end for begin, end in outside if begin <= i < end), None)
        if jump is not None:
            i = jump
            continue
        v = words[i]
        if lo < v < hi and not v & 3 and v not in registered and ends_flow(words[(v - 4 - base) // 4]):
            hits[v].append(base + 4 * i)
            beside = [words[k] for k in (i - 1, i + 1) if 0 <= k < count]
            if i >= 3 and words[i - 3] < words[i - 2] and same(words[i - 3], v) and same(words[i - 2], v):
                known[v] = 'scope'
            elif i + 1 < count and (words[i + 1] == 0xFFFFFFFF or words[i + 1] < 0x1000) and any(
                    0 <= k < count and same(words[k], v) for k in (i - 2, i + 2)):
                known[v] = 'states'
            elif any(same(w, v) and w not in registered for w in beside):
                known[v] = 'table'
        i += 1
    return hits, known


def code_sections(image):
    """(offset, size) of every section with IMAGE_SCN_MEM_EXECUTE, and of .pdata and .reloc."""
    at = struct.unpack_from('<I', image, 0x3C)[0]
    count, optional = struct.unpack_from('<H', image, at + 6)[0], struct.unpack_from('<H', image, at + 20)[0]
    out = []
    for i in range(count):
        head = at + 24 + optional + 40 * i
        size, offset = struct.unpack_from('<II', image, head + 8)
        if struct.unpack_from('<I', image, head + 36)[0] & 0x20000000 or image[head:head + 8].rstrip(b'\0') in (b'.pdata', b'.reloc'):
            out.append((offset, size))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--image', default=os.path.join(ROOT, 'out', 'renut_image.bin'))
    ap.add_argument('--gen', default=os.path.join(ROOT, 'app', 'generated'))
    ap.add_argument('--base', default='82000000', type=lambda s: int(s, 16), help='load address of the image dump (hex)')
    a = ap.parse_args()
    image = open(a.image, 'rb').read()
    secs = sections(image)
    if '.text' not in secs:
        sys.exit('data_code_ptrs: no .text section in %s' % a.image)
    init = gen_file(a.gen, 'init.cpp')
    registered = set(int(m, 16) for m in re.findall(r'\{ 0x([0-9A-Fa-f]{8}),', open(init, encoding='utf-8').read()))
    if not registered:
        sys.exit('data_code_ptrs: no registered functions in %s' % init)
    hits, known = candidates(image, a.base, secs['.text'], code_sections(image), registered)
    starts = sorted(registered)
    for v in sorted(hits, key=lambda t: (known.get(t, ''), t)):
        i = bisect.bisect_right(starts, v) - 1
        inside = 'inside %08X' % starts[i] if i >= 0 else 'before every function'
        print('0x%08X %s, first word %08X%s, held at %s%s' % (
            v, inside, struct.unpack_from('>I', image, v - a.base)[0], ', ' + known[v] if v in known else '',
            ' '.join('0x%08X' % r for r in hits[v][:4]), ' ...' if len(hits[v]) > 4 else ''))
    print('data_code_ptrs: %d candidates, %d more in known tables (%d functions registered)'
          % (len(hits) - len(known), len(known), len(registered)), file=sys.stderr)


if __name__ == '__main__':
    main()
