#!/usr/bin/env python3
"""Port 2040 (brazuca-nx, xsaja, 2026-12-28): the pop of a guest lock-free list as one reservation.

    lwarx r8,0,r3 ; cmpwi ; beq ; lwzx r6,r4,r8 ; stwcx. r6,0,r3 ; bne-

cannot be a compare-and-swap: the head may hold the same value again with another node behind it (sdk/include/rex/ppc/list_pop.h says
what happens then). The peer names its one function; this finds every loop of the kind in any game, in the generated functions and the hot
copies: a compare-and-swap whose new value was read from memory at an address made from the word the lwarx gave. Its line keeps its form
and gets the node's address in place of the value:

    REX_GUEST_CAS_C(ea, p, reserved.s32, __builtin_bswap32(r6.s32))  ->  REX_GUEST_CAS_C(ea, p, reserved.s32, REX_POP_NEXT(REX_RAW_ADDR(...), r6))

A loop whose new value was worked out from such a read (a count in the same word) is left as it is and named: it needs a look by hand.
Beautiful Katamari, Ridge Racer 6 and Sonic & SEGA All-Stars Racing have none: nothing is written there, the header neither.

The last step that touches the text (tools/post_codegen.py; the steps before it know the old line). A second run changes nothing;
--restore gives the text back to the letter. RENUT_LIST_POP=0: not run. -DREX_LIST_POP_OFF: the old compare compiled.

  python tools/list_pop.py --gen app/generated [--check | --restore]
"""
import argparse
import glob
import os
import re
import sys

REG = r'(?:(?:ctx\.|l_|ll_|m_)?r\d+|(?:x|y|rex_t)_r\d+_)'  # (the last: batch 11's locals that stand for a register for a while)
START = re.compile(r'\b(\w+(?:\.\w+)?)\.u32 = \*\(uint32_t\*\)REX_RAW_ADDR\((?:ctx\.)?ea\);')
ASSIGN = re.compile(r'(?:^|[;{\s])(%s)(?:\.(?:u64|s64|u32|s32))? = (.*?);' % REG)  # (without a member: the whole register, a value this step does not follow)
CAS = re.compile(r'\bREX_GUEST_CAS\w*\((?:(?:ctx\.)?ea, )?reinterpret_cast<uint32_t\*>\(REX_RAW_ADDR\((?:ctx\.)?ea\)\), (\w+(?:\.\w+)?)\.s32, ')
VALUE = re.compile(r'__builtin_bswap32\((%s)\.s32\)\)' % REG)
LOAD = re.compile(r'^REX_(?:MM_)?LOADV?_(D_)?U32(?:_R)?\(')
ANY_LOAD = re.compile(r'\bREX_\w*LOAD\w*\(')
LABEL = re.compile(r'^loc_[0-9A-F]{8}:')
END = re.compile(r'^\}')
MARKER = '// renut-ultimate: the pops of lock-free lists as one reservation (tools/list_pop.py, port 2040)\n'
INCLUDE = MARKER + '#include <rex/ppc/list_pop.h>\n'
DONE = re.compile(r'REX_POP_NEXT\(')


def closed(text, at):
    """The index of the bracket that closes the one at text[at], or -1."""
    depth = 0
    for i in range(at, len(text)):
        depth += (text[i] == '(') - (text[i] == ')')
        if not depth:
            return i
    return -1


def arguments(text):
    out, depth, last = [], 0, 0
    for i, c in enumerate(text):
        depth += (c == '(') - (c == ')')
        if c == ',' and not depth:
            out.append(text[last:i].strip())
            last = i + 1
    return out + [text[last:].strip()]


def address(load):
    """The guest address a 32-bit load macro reads, or None when 'load' is not one alone."""
    m = LOAD.match(load)
    if not m or closed(load, m.end() - 1) != len(load) - 1:
        return None
    a = arguments(load[m.end():-1])
    if m.group(1):
        return '%s + (%s)' % (a[0], a[1]) if len(a) == 2 else None
    return a[0] if len(a) == 1 else None


def registers(text):
    return set(re.findall(r'(?<![\w.])%s(?=\.)' % REG, text))


def loops(lines):
    """Every 32-bit lwarx / stwcx. pair: (first line, line of the compare-and-swap)."""
    start = None
    for i, line in enumerate(lines):
        if LABEL.match(line) or END.match(line):
            start = None
        m = START.search(line)
        if m and '#define' not in line:
            start = (i, m.group(1))
        c = CAS.search(line)
        if c and start and '#define' not in line and c.group(1) == start[1]:
            yield start[0], i, start[1]
            start = None


def look(lines, first, last, reserved):
    """None: no pop. (address, register): a pop. A string: the new value comes from the node, but not as it is."""
    c = CAS.search(lines[last])
    v = VALUE.match(lines[last], c.end())
    if not v:
        return None
    word, link, made = set(), {}, set()  # from the lwarx; read through it (its address); worked out from that
    for line in lines[first:last]:
        code = re.sub(r'//.*$', '', line)
        for m in ASSIGN.finditer(code):
            to, text = m.group(1), m.group(2).strip()
            used = registers(text)
            was_word, was_link, was_made = used & word, used & set(link), used & made
            word.discard(to), link.pop(to, None), made.discard(to)
            if re.search(r'(?<![\w.])%s\.' % re.escape(reserved), text):
                word.add(to)
            elif ANY_LOAD.search(text):
                a = address(text)
                if was_word:
                    if a is None:
                        made.add(to)
                    else:
                        link[to] = a
                elif was_link or was_made:
                    made.add(to)
            elif was_link or was_made:
                made.add(to)
            elif was_word:
                word.add(to)
            # A register of the address changed behind the load: the address is another one now.
            for r, a in list(link.items()):
                if r != to and to in registers(a):
                    link.pop(r)
                    made.add(r)
    x = v.group(1)
    if x in link:
        return ('the address is made from the register it goes to' if x in registers(link[x]) else (link[x], x))
    return 'the new value is worked out from a word of the node' if x in made else None


def rewrite(lines):
    done, left = 0, []
    for first, last, reserved in list(loops(lines)):
        found = look(lines, first, last, reserved)
        if isinstance(found, tuple):
            at = VALUE.match(lines[last], CAS.search(lines[last]).end())
            lines[last] = '%sREX_POP_NEXT(REX_RAW_ADDR(%s), %s))%s' % (lines[last][:at.start()], found[0], found[1], lines[last][at.end():])
            done += 1
        elif found:
            left.append((last + 1, found))
    return done, left


def restore(lines):
    done = 0
    for i, line in enumerate(lines):
        while (m := DONE.search(line)):
            end = closed(line, m.end() - 1)
            if end < 0:
                break
            line = '%s__builtin_bswap32(%s.s32)%s' % (line[:m.start()], arguments(line[m.end():end])[-1], line[end + 1:])
            done += 1
        lines[i] = line
    return done


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--gen', required=True)
    a.add_argument('--check', action='store_true', help='write nothing; exit 1 when a pop is still a compare')
    a.add_argument('--restore', action='store_true')
    a = a.parse_args()
    done, there, files, left = 0, 0, 0, []
    for path in sorted(glob.glob(os.path.join(a.gen, 'hot', '*.h')) + glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        there += len(DONE.findall(text))
        if a.restore:
            if not DONE.search(text):
                continue
            lines = text.split('\n')
            n = restore(lines)
        else:
            if 'REX_GUEST_CAS' not in text:
                continue
            lines = text.split('\n')
            ends = ['\r' if l.endswith('\r') else '' for l in lines]
            lines = [l.rstrip('\r') for l in lines]
            n, bad = rewrite(lines)
            left += ['%s:%d: %s' % (os.path.basename(path), at, why) for at, why in bad]
            lines = [l + e for l, e in zip(lines, ends)]
        if n:
            files, done = files + 1, done + n
            if not a.check:
                with open(path, 'w', encoding='utf-8', newline='') as f:
                    f.write('\n'.join(lines))
    wanted = not a.restore and done + there > 0
    for pch in glob.glob(os.path.join(a.gen, '*_pch.h')):
        with open(pch, encoding='utf-8', newline='') as f:
            text = f.read()
        nl = '\r\n' if '\r\n' in text else '\n'
        block = INCLUDE.replace('\n', nl)
        new = text.replace(block, '')
        if wanted:
            new = new + ('' if new.endswith('\n') else nl) + block
        if new != text and not a.check:
            with open(pch, 'w', encoding='utf-8', newline='') as f:
                f.write(new)
    print('list_pop: %d pops of lock-free lists %s in %d files%s' % (
        done, 'put back' if a.restore else 'to make reservations' if a.check else 'made reservations', files,
        ' (%d were)' % there if there and not a.restore else ''))
    for l in left:
        print('list_pop: LEFT AS A COMPARE, look at it by hand: ' + l)
    if a.check and done:
        sys.exit(1)


if __name__ == '__main__':
    main()
