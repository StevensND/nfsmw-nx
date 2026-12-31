"""card_order.py --gen app/generated [--restore]: port 1286 (2026-12-27): a store first, then its page's card.

tools/store_cards.py puts the card in front of a vector store and of a dcbz, as one comma expression:
    REX_CARD(ea), simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea), v);
Every other store marks its card behind itself, and that is the right order. Who reads the cards (Renut's proofs that a vertex
range or a texture did not change) clears a card, then reads the bytes. A thread that marked its card and was stopped before the
store leaves a write no card tells of: the bytes are read as they were, and the card is clear when the store lands. Read in the
code (memory round of 27 December, agent ME), never seen happen. This pass turns the two round:
    simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea), v), REX_CARD(ea);
The compare-and-swaps and the interlocked forms (REX_GUEST_CAS_C, REX_INTERLOCKED_*) are turned round in their macros.

The last step of tools/post_codegen.py that touches the text: the steps before it know the old order. RENUT_CARD_ORDER=0: left as it
was. A second run finds nothing; --restore gives the text back to the letter."""
import argparse
import glob
import os
import re

STORES = r'(?:simde_mm_store_si128|REX_DCBZ128|memset)\('
FIRST = re.compile(r'REX_CARD\(ea\), (?=' + STORES + ')')
BEHIND = ', REX_CARD(ea)'


def _end(line, at):
    """The index behind the bracket that closes the first one at or after 'at' (-1: none on this line)."""
    depth = 0
    for i in range(line.index('(', at), len(line)):
        depth += (line[i] == '(') - (line[i] == ')')
        if not depth:
            return i + 1
    return -1


def turn(line):
    """The card behind its store: (line, how many)."""
    count = at = 0
    while (m := FIRST.search(line, at)):
        end = _end(line, m.end())
        if end < 0:
            at = m.end()
            continue
        line = line[:m.start()] + line[m.end():end] + BEHIND + line[end:]
        count, at = count + 1, end - (m.end() - m.start()) + len(BEHIND)
    return line, count


def turn_back(line):
    count = at = 0
    while (m := re.compile(STORES).search(line, at)):
        end = _end(line, m.start())
        if end < 0 or not line.startswith(BEHIND, end):
            at = m.end()
            continue
        line = line[:m.start()] + 'REX_CARD(ea), ' + line[m.start():end] + line[end + len(BEHIND):]
        count, at = count + 1, end + len('REX_CARD(ea), ')
    return line, count


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--gen', required=True)
    a.add_argument('--restore', action='store_true')
    a = a.parse_args()
    mark, change = (BEHIND, turn_back) if a.restore else ('REX_CARD(ea), ', turn)
    files = places = 0
    for path in sorted(glob.glob(os.path.join(a.gen, 'hot', '*.h')) + glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))):
        with open(path, encoding='utf-8', newline='') as f:
            text = f.read()
        if mark not in text:
            continue
        lines, here = text.split('\n'), 0
        for i, line in enumerate(lines):
            if mark in line:
                lines[i], n = change(line)
                here += n
        if here:
            with open(path, 'w', encoding='utf-8', newline='') as f:
                f.write('\n'.join(lines))
            files, places = files + 1, places + here
    print('card_order: %d cards %s their stores in %d files' % (places, 'put back in front of' if a.restore else 'behind', files))


if __name__ == '__main__':
    main()
