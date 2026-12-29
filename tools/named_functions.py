#!/usr/bin/env python3
"""The guest functions that have a name of their own, shown to the text rules as sub_<address>.

A port may name guest functions in its functions toml (rex_qsort in place of sub_82C08D40; banjo-nx names 4,433). The rules of tools/codegen_batch8.py
and tools/codegen_batch9.py know a call by its form: `f_sub_82C08D40(ctx, base, s, l_r3, ..)` takes l_r3 by reference and may write it. The same call as
`f_rex_qsort(..)` matched none of their patterns, so it wrote nothing: batch 9's i1225 took the answer of rex_XLFQueueIsEmpty for the pointer it was asked
about and dropped the test behind it. So both steps read every text with the addresses and put the names back when they write (in memory only; a program
without named functions is passed through as it is). `sub_<address>` of a function with a name stands in no generated code, so the way back is certain.
"""
import glob
import os
import re

_WORD = re.compile(rb'[A-Za-z_]\w*')
_PREFIX = re.compile(rb'^(?:f_|o_|__imp__)')
_ADDRESS = re.compile(rb'sub_([0-9A-F]{8})')
_LAST_WORD = re.compile(r'\w+\Z')


def function_names(gen):
    """{name: address} of the guest functions that have a name of their own; not the register save and restore stubs, which the rules know"""
    out = {}
    for p in glob.glob(gen + '/*_init.cpp'):
        with open(p, encoding='utf-8', errors='replace') as f:
            for a, n in re.findall(r'\{ *0x([0-9A-Fa-f]{8}), *(\w+) *\}', f.read()):
                if not n.startswith(('sub_', '__imp__', '__save', '__rest')):
                    out[n] = a.upper()
    return out


def by_address(text, names):
    """the text of a plain file with sub_<address> for every named function, where it is defined and where it is called"""
    if not names:
        return text
    parts = text.split('DEFINE_REX_FUNC(')
    for i in range(1, len(parts)):
        n, end, rest = parts[i].partition(')')
        if n in names:
            parts[i] = 'sub_' + names[n] + end + rest
    parts = 'DEFINE_REX_FUNC('.join(parts).split('(ctx, base)')
    for i in range(len(parts) - 1):
        m = _LAST_WORD.search(parts[i], max(0, len(parts[i]) - 300))
        if m:
            n = m.group(0)
            imp = '__imp__' if n.startswith('__imp__') else ''
            if n[len(imp):] in names:
                parts[i] = parts[i][:m.start()] + imp + 'sub_' + names[n[len(imp):]]
    return '(ctx, base)'.join(parts)


class Copies:
    """The hot copies' text, there and back: every word that is a named function's (alone, or behind f_, o_ or __imp__)."""

    def __init__(self, gen):
        self.names = {n.encode(): a.encode() for n, a in function_names(gen).items()}
        self.back = {a: n for n, a in self.names.items()}

    def by_address(self, data):
        if not self.names:
            return data
        if len(self.names) < 20:
            here = {n for n in self.names if n in data}
        else:
            here = {w for w in (_PREFIX.sub(b'', x) for x in set(_WORD.findall(data))) if w in self.names}
        if not here:
            return data
        word = re.compile(rb'\b(f_|o_|__imp__)?(%s)\b' % b'|'.join(re.escape(n) for n in sorted(here, key=len, reverse=True)))
        return word.sub(lambda m: (m.group(1) or b'') + b'sub_' + self.names[m.group(2)], data)

    def by_name(self, data):
        if not self.names or (len(self.names) < 20 and not any(a in data for a in self.back)):
            return data
        return _ADDRESS.sub(lambda m: self.back.get(m.group(1), m.group(0)), data)
