#!/usr/bin/env python3
"""Game-code batch 4, idea 259 (renut-ultimate, 2026-12-14): a linker script with the busy variables of app/config/hot_data.txt
(tools/hot_data.py says what they are and why) side by side at the front of .data.

    python tools/hot_data_ld.py --ld <libnx switch.ld or the build's own> --list app/config/hot_data.txt --out <build>/switch-hot.ld

Each group begins on a cache line of its own, so no thread's writes reach another's line. Inside a group the busiest come first,
a line's worth at a time, each line's larger ones before its smaller ones (no holes between them); what is 48 bytes or more, or a
cache line by itself, follows the small ones. A variable that starts at zero (.bss) is stored in the file with the rest: some KB.
Nothing else moves, and a name the build does not have matches nothing. The script is the given one otherwise; one that is not
laid out as expected stops the configure.
"""
import argparse
import os
import sys

ANCHOR = '*(.data .data.* .gnu.linkonce.d.*)'


def groups(path):
    out, name = [], None
    for l in open(path, encoding='utf-8'):
        l = l.split('#')[0].strip() if l.lstrip().startswith('#') else l.strip()
        if not l:
            continue
        if l.startswith('['):
            name = l.strip('[]')
            out.append((name, []))
            continue
        q = l.split()
        if len(q) < 2 or not q[0].startswith(('.data.', '.bss.')) or not q[1].isdigit() or not out:
            sys.exit('hot_data_ld: %s: not "section bytes [samples]": %s' % (path, l))
        out[-1][1].append((q[0], int(q[1])))
    return out


def order(rows):
    small, large = [r for r in rows if r[1] < 48], [r for r in rows if r[1] >= 48]
    out, line, used = [], [], 0
    for r in small:
        if used + r[1] > 64:
            out += sorted(line, key=lambda x: -x[1])
            line, used = [], 0
        line.append(r)
        used += r[1]
    return out + sorted(line, key=lambda x: -x[1]) + large


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ld', required=True)
    ap.add_argument('--list', required=True)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    text = open(a.ld, encoding='utf-8').read()
    if text.count(ANCHOR) != 1:
        sys.exit('hot_data_ld: %s has no single "%s" to put the busy variables before' % (a.ld, ANCHOR))
    part, n, size = ['/* tools/hot_data_ld.py (idea 259): the busy variables, by who uses them */', '__rex_hot_data_start = .;'], 0, 0
    for name, rows in groups(a.list):
        if not rows:
            continue
        part.append('. = ALIGN(64); /* %s */' % name.replace('*/', ''))
        for section, bytes_ in order(rows):
            # (LTO gives a file's own variables a suffix)
            part.append('*(%s %s.lto_priv.*)' % (section, section))
            n += 1
            size += bytes_
    part += ['. = ALIGN(64);', '__rex_hot_data_end = .;']
    text = text.replace(ANCHOR, '\n\t\t'.join(part) + '\n\t\t' + ANCHOR)
    if not os.path.isfile(a.out) or open(a.out, encoding='utf-8').read() != text:
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    print('hot_data_ld: %d variables, %d bytes' % (n, size))


if __name__ == '__main__':
    main()
