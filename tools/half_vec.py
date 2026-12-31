#!/usr/bin/env python3
"""Port 2042 (brazuca-nx, xsaja, 2026-12-28): vupkd3d128 and vpkd3d128 of 16-bit floats as one vector operation on the Switch.

The generator's text of either is two or four lanes of integer statements, each with a test and a branch (sdk/src/codegen/builders/vector.cpp,
FLOAT16_2 and FLOAT16_4). In their place, in the generated functions and the hot copies, goes one line of rex/ppc/half_vec.h:

    REX_UNPACK_HALF4(vD, vS);      REX_UNPACK_HALF2(vD, vS);      REX_PACK_HALF4(vD, 4, vS);      REX_PACK_HALF2(vD, 2, vS);

(The peer has the four-lane forms, and the pack to the upper half only.) Taken only where the text is the generator's to the letter, lane by
lane in its order, with its own two scratch names; a pack whose source is its target stays. The scratch registers are not written any more: the
generator writes them before every read. Exact, on the PC too: half_vec.h.

A late step of tools/post_codegen.py: the steps before it know the old text. A second run changes nothing; --restore gives the text back to the
letter. RENUT_HALF_VEC=0: not run. -DREX_HALF_LANES: lane by lane on the Switch too.

  python tools/half_vec.py --gen app/generated [--restore]
"""
import argparse
import glob
import os
import re

REG = r'[A-Za-z_]\w*(?:\.\w+)?'
MARKER = '// renut-ultimate: 16-bit floats in the vector unit (tools/half_vec.py, port 2042)\n'
INCLUDE = MARKER + '#include <rex/ppc/half_vec.h>\n'


def unpack_text(d, s, lanes):
    """The generator's lines for lanes [(index in the source, index in the target), ...]."""
    out = []
    for a, b in lanes:
        out += ['\ttemp.u32 = %s.u16[%d];' % (s, a),
                '\tvTemp.u32[0] = ((temp.u32 & 0x8000) << 16) | (((temp.u32 & 0x7C00) + 0x1C000) << 13) | ((temp.u32 & 0x03FF) << 13);',
                '\tif ((temp.u32 & 0x7C00) == 0) vTemp.u32[0] = (temp.u32 & 0x8000) << 16;',
                '\t%s.u32[%d] = vTemp.u32[0];' % (d, b)]
    return out


def pack_text(d, s, lanes):
    out = []
    for a, b in lanes:
        out += ['\ttemp.u32 = (%s.u32[%d]&0x7FFFFFFF);' % (s, a),
                '\tvTemp.u8[0] = (temp.f32 != temp.f32) || (temp.f32 > 65504.0f) ? 0xFF : ((%s.u32[%d]&0x7f800000)>>23);' % (s, a),
                '\ttemp.u16 = vTemp.u8[0] != 0xFF ? ((%s.u32[%d]&0x7FE000)>>13) : 0x0;' % (s, a),
                '\t%s.u16[%d] = vTemp.u8[0] != 0xFF ? (vTemp.u8[0] > 0x70 ? (((vTemp.u8[0]-0x70)<<10)+temp.u16) : (0x71-vTemp.u8[0] > 31 ? 0x0 : '
                '((0x400+temp.u16)>>(0x71-vTemp.u8[0])))) : 0x7FFF;' % (d, b),
                '\t%s.u16[%d] |= ((%s.u32[%d]&0x80000000)>>16);' % (d, b, s, a)]
    return out


UNPACKS = {'REX_UNPACK_HALF4': [(3, 3), (2, 2), (1, 1), (0, 0)], 'REX_UNPACK_HALF2': [(1, 3), (0, 2)]}
FIRST_UNPACK = re.compile(r'^\ttemp\.u32 = (%s)\.u16\[([31])\];$' % REG)
UNPACK_TO = re.compile(r'^\t(%s)\.u32\[3\] = vTemp\.u32\[0\];$' % REG)
FIRST_PACK = re.compile(r'^\ttemp\.u32 = \((%s)\.u32\[3\]&0x7FFFFFFF\);$' % REG)
PACK_TO = re.compile(r'^\t(%s)\.u16\[([1357])\] = vTemp\.u8\[0\] != 0xFF \? ' % REG)
MACRO = re.compile(r'^\t(REX_(?:UN)?PACK_HALF[24])\((%s), (?:(\d), )?(%s)\);$' % (REG, REG))


def pack_lanes(count, at):
    return [(3 - i, at + count - 1 - i) for i in range(count)]


def rewrite(lines):
    """(the new lines, unpacks, packs)"""
    out, i, unpacks, packs = [], 0, 0, 0
    while i < len(lines):
        line = lines[i]
        if line.startswith('\ttemp.u32 = '):
            m = FIRST_UNPACK.match(line)
            t = m and i + 3 < len(lines) and UNPACK_TO.match(lines[i + 3])
            if t:
                name = 'REX_UNPACK_HALF4' if m[2] == '3' else 'REX_UNPACK_HALF2'
                want = unpack_text(t[1], m[1], UNPACKS[name])
                if lines[i:i + len(want)] == want and not {t[1], m[1]} & {'temp', 'vTemp'}:
                    out.append('\t%s(%s, %s);' % (name, t[1], m[1]))
                    i, unpacks = i + len(want), unpacks + 1
                    continue
            m = FIRST_PACK.match(line)
            t = m and i + 3 < len(lines) and PACK_TO.match(lines[i + 3])
            if t and t[1] != m[1] and not {t[1], m[1]} & {'temp', 'vTemp'}:
                for count in (4, 2):  # (four lanes begin as two do)
                    at = int(t[2]) - count + 1
                    want = pack_text(t[1], m[1], pack_lanes(count, at)) if at >= 0 else None
                    if want and lines[i:i + len(want)] == want:
                        out.append('\tREX_PACK_HALF%d(%s, %d, %s);' % (count, t[1], at, m[1]))
                        i, packs = i + len(want), packs + 1
                        break
                else:
                    out.append(line)
                    i += 1
                continue
        out.append(line)
        i += 1
    return out, unpacks, packs


def restore(lines):
    out, n = [], 0
    for line in lines:
        m = MACRO.match(line) if '_HALF' in line else None
        if not m:
            out.append(line)
            continue
        n += 1
        out += unpack_text(m[2], m[4], UNPACKS[m[1]]) if m[1] in UNPACKS else pack_text(m[2], m[4], pack_lanes(int(m[1][-1]), int(m[3])))
    return out, n


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--gen', required=True)
    a.add_argument('--restore', action='store_true')
    a = a.parse_args()
    total, files, there = [0, 0], 0, 0
    for path in sorted(glob.glob(os.path.join(a.gen, 'hot', '*.h')) + glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        there += (here := len(re.findall(r'\bREX_(?:UN)?PACK_HALF[24]\(', text)))
        if not (here if a.restore else ('0x1C000) << 13' in text or '&0x7FE000)>>13' in text)):
            continue
        nl = '\r\n' if '\r\n' in text else '\n'
        lines = text.split(nl)
        if a.restore:
            lines, n = restore(lines)
            got = (n, 0)
        else:
            lines, *got = rewrite(lines)
        if sum(got):
            files, total = files + 1, [x + y for x, y in zip(total, got)]
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write(nl.join(lines))
    for pch in glob.glob(os.path.join(a.gen, '*_pch.h')):
        with open(pch, encoding='utf-8', newline='') as f:
            text = f.read()
        nl = '\r\n' if '\r\n' in text else '\n'
        block = INCLUDE.replace('\n', nl)
        new = text.replace(block, '')
        if not a.restore and sum(total) + there:
            new += ('' if new.endswith('\n') else nl) + block
        if new != text:
            with open(pch, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
    if a.restore:
        print('half_vec: %d put back in %d files' % (total[0], files))
    else:
        print('half_vec: %d unpacks and %d packs of 16-bit floats in the vector unit, in %d files' % (*total, files))


if __name__ == '__main__':
    main()
