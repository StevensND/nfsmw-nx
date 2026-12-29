"""Port 1221 (fh1-nx, KazekiKitten, d8df1300, 2026-12-26): the address of an instruction in the generated code.

The code generator writes one comment an instruction, so the tools count comments from the function's start. A jump table
that lies inside a function has none: every address behind it came out too low by the table's words (674 of the 37,526
functions of Beautiful Katamari, by 4 to 14 words), and a rule made for a real address went to another load or to none. A
label names its own address, so the count starts again from it. Not from the labels our own passes make (loc_F0000001):
tools/miss_report.py and tools/runahead_rules.py took those for addresses.
"""
import re

LABEL = re.compile(r'^\s*loc_([0-9A-F]{8}):')
MOST = 0x100000     # no function is that long: a label further on names no place in it


def at_label(line, func, k):
    """The instructions from `func` up to `line` if it is a label of that function's; else `k`, the count so far."""
    m = LABEL.match(line)
    if m:
        n = int(m.group(1), 16) - func
        if 0 <= n < MOST and n % 4 == 0:
            return n // 4
    return k
