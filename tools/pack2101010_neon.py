#!/usr/bin/env python3
"""Port 687 (prototype-nx, 2026-11-28): the localized copies' scalar vpkd3d128 type-2 packs as one exact NEON call.

The generator writes `vpkd3d128 vD,vS,2,1,K` (one 2:10:10:10 word into lane K) as ten statements: a clamp of each
lane with branches, its low bits masked and shifted, the word or-ed together in vTemp.u32[0] and stored into lane K.
This rewrites exactly that block in app/generated/hot/n_*.h into

    vTemp.u32[0] = renut::pack::Pack2101010(<source>.f32);
    <dest>.u32[K] = vTemp.u32[0];

(app/src/cpu/hot/renut_pack.h: the same compares, the same selects, the same bits). The source is read whole before the
destination lane is written, as in the scalar form. The scratch `temp` the scalar form leaves holding lane 0's clamp is
not set: every generated statement writes temp before it reads it (checked by --check-temp on the copies: a read of `temp`
before a write in the lines after the rewrite is reported, and the file left as it was).

  python tools/pack2101010_neon.py [--hot app/generated/hot] [--check]
Run after tools/localize_native.py (post_codegen.py; RENUT_PACK2101010_OFF=1 there skips it). Idempotent. It says how
many packs it rewrote, in how many copies, and how many scalar lines are left (a block of another shape: not touched).
--check: change nothing, exit 1 if a scalar block is left.
"""
import argparse
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

V = r'(l_v\d+|ctx\.v\d+)'
LANE10 = (r'\ttemp\.f32 = {s}\.f32\[{i}\] < kPack2101010_Min10 \? kPack2101010_Min10 : \({s}\.f32\[{i}\] > '
          r'kPack2101010_Max10 \? kPack2101010_Max10 : {s}\.f32\[{i}\]\);\n')
BLOCK = re.compile(
    r'\tvTemp\.u32\[0\] = 0;\n'
    r'\ttemp\.f32 = (?P<s>' + V + r')\.f32\[3\] < kPack2101010_Min10 \? kPack2101010_Min10 : \((?P=s)\.f32\[3\] > '
    r'kPack2101010_Max10 \? kPack2101010_Max10 : (?P=s)\.f32\[3\]\);\n'
    r'\tvTemp\.u32\[0\] = temp\.u32 & 0x3FF;\n'
    + LANE10.format(s='(?P=s)', i=2) +
    r'\tvTemp\.u32\[0\] \|= \(temp\.u32 & 0x3FF\) << 10;\n'
    + LANE10.format(s='(?P=s)', i=1) +
    r'\tvTemp\.u32\[0\] \|= \(temp\.u32 & 0x3FF\) << 20;\n'
    r'\ttemp\.f32 = (?P=s)\.f32\[0\] < kPack2101010_Min2 \? kPack2101010_Min2 : \((?P=s)\.f32\[0\] > '
    r'kPack2101010_Max2 \? kPack2101010_Max2 : (?P=s)\.f32\[0\]\);\n'
    r'\tvTemp\.u32\[0\] \|= \(temp\.u32 & 0x3\) << 30;\n'
    r'\t(?P<d>' + V + r')\.u32\[(?P<k>[0-3])\] = vTemp\.u32\[0\];\n')
TEMP_READ = re.compile(r'\btemp\.(?:f32|u32|f64|u64|s32|s64)\b')
TEMP_WRITE = re.compile(r'^\s*temp\.(?:f32|u32|f64|u64|s32|s64)\s*=[^=]')


def rewrite(text):
    """(new text, packs rewritten, packs left alone because a read of `temp` follows before any write of it)."""
    done = [0, 0]

    def sub(m):
        # What follows the block in the function: the scalar form leaves temp holding lane 0's clamp, the call does not.
        rest = text[m.end():m.end() + 4000]
        for line in rest.split('\n'):
            if TEMP_WRITE.match(line):
                break
            if TEMP_READ.search(line):
                done[1] += 1
                return m.group(0)
        done[0] += 1
        return ('\tvTemp.u32[0] = renut::pack::Pack2101010(%s.f32);\n\t%s.u32[%s] = vTemp.u32[0];\n'
                % (m.group('s'), m.group('d'), m.group('k')))

    new = BLOCK.sub(sub, text)
    return new, done[0], done[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--hot', default=os.path.join(ROOT, 'app', 'generated', 'hot'))
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    total = left = files = kept = 0
    for path in sorted(glob.glob(os.path.join(a.hot, 'n_*.h'))):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        new, n, k = rewrite(text)
        left += new.count('kPack2101010_Min10')
        kept += k
        if n and not a.check:  # renut_pack.h comes in through cpu/hot/banjo_hand_natives.h
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
            files += 1
        total += n
    print(f'pack2101010_neon: {total} packs rewritten in {files} copies; {left} scalar pack lines left '
          f'({kept} blocks kept because a read of temp follows)')
    if a.check and left:
        sys.exit(1)


if __name__ == '__main__':
    main()
