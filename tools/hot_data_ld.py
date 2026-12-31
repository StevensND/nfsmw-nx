#!/usr/bin/env python3
"""Game-code batch 4, idea 259 (renut-ultimate, 2026-12-14): a linker script with the busy variables of app/config/hot_data.txt
(tools/hot_data.py says what they are and why) side by side at the front of .data.

    python tools/hot_data_ld.py --ld <libnx switch.ld or the build's own> --list app/config/hot_data.txt --out <build>/switch-hot.ld

Each group begins on a cache line of its own, so no thread's writes reach another's line. Inside a group the busiest come first,
a line's worth at a time, each line's larger ones before its smaller ones (no holes between them); what is 48 bytes or more, or a
cache line by itself, follows the small ones. A variable that starts at zero (.bss) is stored in the file with the rest: some KB.
Nothing else moves, and a name the build does not have matches nothing. The script is the given one otherwise; one that is not
laid out as expected stops the configure.

Each group's place has names of its own as well, __rex_hot_<group>_start and _end (port 1562: "renut render" is
__rex_hot_renut_render_start), for a thread that asks for all of its lines at once.

--code LIST (port 1562; memory round 3, 2026-12-27): the functions of app/config/frame_code.txt (tools/hot_code.py) side by side in
.text, the busiest first, a block a thread ("[renut render]" is between __rex_code_renut_render_start and _end; port 1564: "[renut stage]"
too): what that thread runs in a frame, which it asks for in one burst after a long wait (backend/cold_start.h). A function in two lists lies
in the first one's block. The same code at other addresses. Its unlikely parts stay with the others'. A script without the place expected (a
pinned or a BOLT layout) is left without the blocks, with a word about it.

--no-fini-array (port 1469; host code round, 2026-12-27, idea 6675): .fini_array, the list of the destructors of global objects, is
left out. Nothing in a Switch program reads that list (libnx's start code never calls newlib's __libc_fini_array, which is not
even linked, and sdk/src/ui/windowed_app_main_switch.cpp ends the process itself), but the script's KEEP held every one of these
destructors in the program, about 250 KB of code that can never run. The objects themselves and their constructors stay.
"""
import argparse
import os
import re
import sys

ANCHOR = '*(.data .data.* .gnu.linkonce.d.*)'
CODE_ANCHOR = '*(.text.unlikely .text.*_unlikely .text.unlikely.*)'  # libnx's script: the first input of .text behind the start code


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


def symbol(group, front='__rex_hot_'):
    return front + re.sub(r'[^A-Za-z0-9]+', '_', group).strip('_')


def code_list(path):
    """The patterns of a list of functions, a list a '[thread]': 'name [bytes samples]' a line, a name that ends in * begins theirs."""
    out = []
    for l in open(path, encoding='utf-8'):
        q = l.split()
        if not q or q[0].startswith('#'):
            continue
        if q[0].startswith('['):
            out.append((l.strip().strip('[]'), []))
            continue
        if not re.match(r'^[A-Za-z_][A-Za-z0-9_.$]*\*?$', q[0]) or len(q[0]) < 4 or not out:
            sys.exit('hot_data_ld: %s: not a function: %s' % (path, l.strip()))
        out[-1][1].append(q[0])
    return out


def with_code(text, lists):
    """The script with these functions' sections in front of .text's others."""
    if text.count(CODE_ANCHOR) != 1:
        return text, "; .text is not laid out as libnx's, the frame's code stays where it is"
    # (.text.hot.: an attribute's or a profile's; a clone, .isra.0 or LTO's .lto_priv.0, has the name in front)
    part = ['/* tools/hot_data_ld.py --code (port 1562): what a thread runs in a frame */']
    for thread, names in lists:
        name = symbol(thread, '__rex_code_')
        part += ['. = ALIGN(64);', name + '_start = .;']
        for n in names:
            both = [n] if n.endswith('*') else [n, n + '.*']
            part.append('*(%s)' % ' '.join('.text.%s .text.hot.%s' % (x, x) for x in both))
        part += ['. = ALIGN(64);', name + '_end = .;']
    return text.replace(CODE_ANCHOR, '\n\t\t'.join(part + [CODE_ANCHOR])), '; %s functions of the frame together' % (
        ' + '.join(str(len(names)) for _, names in lists) or 'no')


def without_fini_array(text):
    """The script with .fini_array's output section replaced by /DISCARD/, and a word about it; the script as it is when that
    section is not there exactly once in the form libnx writes it."""
    section = re.compile(r'\.fini_array\s*:\s*\{[^{}]*\}[^\S\n]*(:\w+)?')
    if len(section.findall(text)) != 1:
        return text, '; .fini_array not found, left as it is'
    return section.sub('/DISCARD/ : { *(.fini_array .fini_array.* .dtors .dtors.*) }', text), '; no .fini_array'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ld', required=True)
    ap.add_argument('--list', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--no-fini-array', action='store_true')
    ap.add_argument('--code')
    a = ap.parse_args()
    text = open(a.ld, encoding='utf-8').read()
    if text.count(ANCHOR) != 1:
        sys.exit('hot_data_ld: %s has no single "%s" to put the busy variables before' % (a.ld, ANCHOR))
    part, n, size = ['/* tools/hot_data_ld.py (idea 259): the busy variables, by who uses them */', '__rex_hot_data_start = .;'], 0, 0
    for name, rows in groups(a.list):
        if not rows:
            continue
        part.append('. = ALIGN(64); /* %s */' % name.replace('*/', ''))
        part.append(symbol(name) + '_start = .;')
        for section, bytes_ in order(rows):
            # (LTO gives a file's own variables a suffix)
            part.append('*(%s %s.lto_priv.*)' % (section, section))
            n += 1
            size += bytes_
        part.append(symbol(name) + '_end = .;')
    part += ['. = ALIGN(64);', '__rex_hot_data_end = .;']
    text = text.replace(ANCHOR, '\n\t\t'.join(part) + '\n\t\t' + ANCHOR)
    fini = code = ''
    if a.code:
        text, code = with_code(text, code_list(a.code))
    if a.no_fini_array:
        text, fini = without_fini_array(text)
    if not os.path.isfile(a.out) or open(a.out, encoding='utf-8').read() != text:
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    print('hot_data_ld: %d variables, %d bytes%s%s' % (n, size, code, fini))


if __name__ == '__main__':
    main()
