"""renut-ultimate (2026-12-09, game-code ideas 24 and 25; docs/game-code-ideas.md): per generated function, its activity
in a PGO run of the Switch build, from the profile's .gcda files alone (pgo-inplace/, the in-place build's; pgo/, the
hooked one's), no .gcno needed.

GCC writes each function's ident as its profile_id, for a public symbol crc32(assembler name) & 0x7fffffff, 0 made 1
(gcc/coverage.cc, coverage_compute_profile_id; GCC's crc32 is the big-endian polynomial 0x04c11db7 over the string and
its NUL). The generated functions are public: sub_XXXXXXXX (the copy in place, or the generated one) and
__imp__sub_XXXXXXXX (the original behind a hook). The activity of a function is the sum of its arc counts (each arc
the run took, once per time): not instructions, but it ranks the functions of one run. GCC 12's format: a 16-byte
header (magic, version, stamp, checksum), an all-zero counter record has a negative length and no payload.

  python tools/pgo_activity.py pgo-inplace [--gen app/generated] [--top 40]
"""
import argparse
import glob
import os
import re
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TAG_FUNCTION = 0x01000000
TAG_ARCS = 0x01A10000


def crc32_gcc(chksum, s):
    for ch in s.encode() + b'\0':
        value = ch << 24
        for _ in range(8):
            fb = 0x04C11DB7 if ((value ^ chksum) & 0x80000000) else 0
            chksum = ((chksum << 1) ^ fb) & 0xFFFFFFFF
            value = (value << 1) & 0xFFFFFFFF
    return chksum


def profile_id(name):
    c = crc32_gcc(0, name) & 0x7FFFFFFF
    return c + (not c)


def read_gcda(path):
    """[(ident, [arc counts])] of one .gcda."""
    data = open(path, 'rb').read()
    if len(data) < 16 or data[:4] not in (b'adcg', b'gcda'):
        return []
    fmt = '<I' if data[:4] == b'adcg' else '>I'

    def u32(o):
        return struct.unpack_from(fmt, data, o)[0]
    o, out, cur = 16, [], None
    while o + 8 <= len(data):
        tag, length = u32(o), u32(o + 4)
        o += 8
        if length & 0x80000000:
            if cur is not None and tag == TAG_ARCS:
                cur[1].extend([0] * ((0x100000000 - length) // 8))
            continue
        if o + length > len(data):
            break
        if tag == TAG_FUNCTION:
            cur = [u32(o), []]
            out.append(cur)
        elif tag == TAG_ARCS and cur is not None:
            cur[1].extend(u32(o + 8 * k) | (u32(o + 8 * k + 4) << 32) for k in range(length // 8))
        o += length
    return out


def generated_names(gen):
    """{profile_id: 'sub_XXXXXXXX'} for every generated function and its __imp__ original."""
    names = {}
    for f in glob.glob(os.path.join(gen, '*.cpp')):
        for m in re.finditer(r'(?:DEFINE_REX_FUNC|PPC_FUNC_IMPL)\((?:__imp__)?(sub_[0-9A-F]{8})\)',
                             open(f, encoding='utf-8').read()):
            for n in (m.group(1), '__imp__' + m.group(1)):
                names[profile_id(n)] = m.group(1)
    return names


def activity(pgo_dir, gen):
    """({'sub_X': arc activity}, matched records, other records) of the .gcda files in pgo_dir."""
    names = generated_names(gen)
    act, matched, other = {}, 0, 0
    for path in glob.glob(os.path.join(pgo_dir, '*.gcda')):
        for ident, counts in read_gcda(path):
            sub = names.get(ident)
            if sub:
                matched += 1
                act[sub] = act.get(sub, 0) + sum(counts)
            else:
                other += 1
    return act, matched, other


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('pgo')
    ap.add_argument('--gen', default=os.path.join(ROOT, 'app', 'generated'))
    ap.add_argument('--top', type=int, default=40)
    a = ap.parse_args()
    act, matched, other = activity(a.pgo, a.gen)
    total = sum(act.values()) or 1
    print('pgo_activity: %d records of generated functions (%d others), %d functions ran' %
          (matched, other, sum(1 for v in act.values() if v)))
    for sub, v in sorted(act.items(), key=lambda kv: -kv[1])[:a.top]:
        print('  %s %12d  %6.3f %%' % (sub, v, 100.0 * v / total))


if __name__ == '__main__':
    main()
