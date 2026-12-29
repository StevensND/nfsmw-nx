#!/usr/bin/env python3
"""Port 1922: the words the settings' descriptions are packed with (sdk/include/rex/cvar_words.h).

    python tools/cvar_words.py [--write]

reads every REXCVAR_DEFINE_* of the tree, learns the words, says how small the descriptions get, and with --write makes the header.
There is no need to run it when a setting is added or its text changes: any text can be packed with the words there are (rex/cvar_text.h
does it, in the compiler, and proves that it comes back); new words would only pack it better.

A packed text is a row of bytes that ends with 0:
    9, 10, 32 ... 126   the letter itself
    the bytes ONE       a word each, the most used
    the bytes LEAD      with the byte behind them (1 ... 255), a word of the others
    RAW                 the byte behind it as it is (a letter that is none of these)
"""
import collections
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = 'sdk/include/rex/cvar_words.h'
LETTERS = {9, 10} | set(range(32, 127))
FREE = [c for c in range(1, 256) if c not in LETTERS]  # 158
LEADS = 8
RAW, LEAD, ONE = FREE[0], FREE[1:1 + LEADS], FREE[1 + LEADS:]
LONGEST = 48
STRING = r'"(?:[^"\\]|\\.)*"'
ESCAPES = {'n': '\n', 't': '\t', '"': '"', '\\': '\\', "'": "'"}


def arguments(text, at):
    """The arguments of the macro call whose '(' is at `at`."""
    out, depth, start, i = [], 0, at + 1, at
    while i < len(text):
        c = text[i]
        if c == '"':
            i = re.compile(STRING, re.S).match(text, i).end()
            continue
        if c == "'":
            i = re.compile(r"'(?:[^'\\]|\\.)*'").match(text, i).end()
            continue
        if text.startswith('//', i):
            i = text.find('\n', i)
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
            if not depth:
                return out + [text[start:i]]
        elif c == ',' and depth == 1:
            out.append(text[start:i])
            start = i + 1
        i += 1
    return []


def literal(text):
    """The string of an argument that is nothing but string literals, or None."""
    text = re.sub(r'(?m)//(?=(?:[^"]*"[^"]*")*[^"]*$).*$', '', text)
    if re.sub(STRING, '', text, flags=re.S).strip():
        return None
    parts = [s[1:-1] for s in re.findall(STRING, text, re.S)]
    if not parts or re.search(r'\\[^nt"\\\']', ''.join(parts)):
        return None
    return ''.join(re.sub(r'\\(.)', lambda m: ESCAPES[m.group(1)], p) for p in parts)


def descriptions(root=ROOT):
    """name -> description, of every setting whose text can be read out of the sources."""
    out = {}
    for base in ('app/src', 'sdk/src', 'app/generated'):
        for folder, _, names in os.walk(os.path.join(root, base)):
            for n in sorted(names):
                if not n.endswith(('.cpp', '.h', '.inl', '.c')):
                    continue
                with open(os.path.join(folder, n), encoding='utf-8', errors='replace') as f:
                    text = f.read()
                for m in re.finditer(r'^[ \t]*REXCVAR_DEFINE_(?:BOOL|U?INT(?:32|64)|DOUBLE|STRING|COMMAND|COMMAND_ARGS)\(', text, re.M):
                    a = arguments(text, m.end() - 1)
                    d = literal(','.join(a[3:])) if len(a) >= 4 else None
                    if d:
                        out[a[0].strip()] = d
    return out


def made_texts(n=700):
    """The forms tools/localize_native.py gives the keys of its copies, with numbers drawn by a fixed rule: a game's tree has a thousand of
    them in app/generated, this tree none."""
    seed, out = 1, []
    here = ' (not read: this build has the copies in place)'

    def draw(top):
        nonlocal seed
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        return (seed >> 8) % top
    for i in range(n):
        sub = 'sub_82%06X' % (draw(0x400000) * 4 & 0xFFFFFF)
        samples, size, callees = draw(12) if i % 3 else draw(4000), draw(40) * 4 if i % 2 else draw(900), draw(6)
        if i % 14 < 12:
            t = 'Bulk localized copy of %s: %d console samples, %d instructions, %d direct callees' % (sub, samples, size, callees)
            t += ', PGO %d.%02d %% of the arc activity' % (draw(3), draw(100)) if i % 14 == 11 else ''
        elif i % 14 == 12:
            t = 'Native localized copy of %s: Main XThread: PC %d.%02d %% of busy samples (%d samples, windows %d-%d); rank %d' % (
                sub, draw(3), draw(100), samples, draw(9), 10 + draw(90), draw(200))
        else:
            t = ('Native localized copy of %s: hand-written native in front of its copy (hand.txt: SDK library natives 2026-12-17, XAudio '
                 'glue) [ported from PGR3 82%06X by tools/port_natives.py]' % (sub, draw(0x400000) * 4 & 0xFFFFFF))
        out.append(t + here)
    return out


def pack(text, words, longest=LONGEST):
    """The bytes of a text (without the 0): the longest word that fits, from the left (what rex/cvar_text.h does)."""
    data, out, used, i = text.encode('utf-8'), bytearray(), [], 0
    while i < len(data):
        for n in range(min(longest, len(data) - i), 1, -1):
            code = words.get(data[i:i + n])
            if code is not None:
                out += code
                used.append(data[i:i + n])
                i += n
                break
        else:
            out += bytes([data[i]]) if data[i] in LETTERS else bytes([RAW, data[i]])
            i += 1
    return bytes(out), used


def unpack(packed, names):
    out, i = bytearray(), 0
    while i < len(packed):
        c = packed[i]
        if c in LETTERS:
            out.append(c)
        elif c == RAW:
            i += 1
            out.append(packed[i])
        elif c in LEAD:
            i += 1
            out += names[len(ONE) + LEAD.index(c) * 255 + packed[i] - 1]
        else:
            out += names[ONE.index(c)]
        i += 1
    return out.decode('utf-8')


def codes(names):
    """word -> its bytes, of the list of words (the most used first)."""
    return {w: bytes([ONE[i]]) if i < len(ONE) else bytes([LEAD[(i - len(ONE)) // 255], (i - len(ONE)) % 255 + 1])
            for i, w in enumerate(names)}


def learn(texts, rounds=14):
    data = [t.encode('utf-8') for t in texts]
    count, before = collections.Counter(), None
    for n in range(2, LONGEST + 1):
        c = collections.Counter()
        for t in data:
            for i in range(len(t) - n + 1):
                if before is None or t[i:i + n - 1] in before:
                    c[t[i:i + n]] += 1
        before = {k for k, v in c.items() if v >= (30 if n == 2 else 10)}
        count.update({k: c[k] for k in before})
        if not before:
            break
    room = len(ONE) + LEADS * 255
    # (a word inside a longer one that is there as often is no word)
    whole = set(count)
    for k, v in count.items():
        for part in (k[1:], k[:-1]):
            if count.get(part) == v:
                whole.discard(part)
    names = sorted(whole, key=lambda k: -count[k] * (len(k) - 1.5))[:room * 6]
    best = None
    for step in range(rounds):
        words = codes(names[:room]) | {w: b'\1\1' for w in names[room:]}
        size, used = 0, collections.Counter()
        for t in texts:
            p, u = pack(t, words)
            size += len(p)
            used.update(u)
        table = sum(len(w) + 1 for w in names)
        if len(names) <= room and (best is None or size + table < best[0]):
            best = (size + table, list(names))
        keep = max(room, int(room * 6 * 0.6 ** (step + 1)))
        names = sorted((w for w in names if used[w] * (len(w) - 2) > len(w) + 1 or used[w] > 400), key=lambda w: -used[w] * (len(w) - 2) + len(w))[:keep]
        one = set(sorted(names, key=lambda w: -used[w])[:len(ONE)])
        names = sorted(names, key=lambda w: (w not in one, -used[w], w))
        print('  round %d: %d bytes, %d words of %d bytes' % (step + 1, size, len(words), table))
    return best[1]


def header(names):
    def quoted(data):
        lines, line = [], ''
        for b in data:
            c = chr(b)
            t = '\\\\' if c == '\\' else '\\"' if c == '"' else c if 32 <= b < 127 and c != '?' else '\\%03o' % b
            if len(line) + len(t) > 130:
                lines.append(line)
                line = ''
            line += t
        return '\n'.join('    "%s"' % x for x in lines + [line])
    # sorted for the packer: by the first two letters, the longest first
    order = sorted(range(len(names)), key=lambda i: (names[i][:2], -len(names[i]), names[i]))
    text = b''.join(bytes([len(names[i])]) + names[i] for i in range(len(names)))
    ranks = b''.join(bytes([i // 250 + 1, i % 250 + 1]) for i in order)
    return ('// Generated by tools/cvar_words.py (port 1922): the words the settings\' descriptions are packed with. Do not edit.\n'
            '#pragma once\n\nnamespace rex::cvar::text {\n\n'
            'inline constexpr unsigned kWords = %d;\n'
            '// Each word behind its length, by number: the first %d are one byte in a packed text.\n'
            'inline constexpr char kWordList[] =\n%s;\n'
            '// Their numbers (n / 250 + 1, n %% 250 + 1) by their first two letters, the longest first.\n'
            'inline constexpr char kWordOrder[] =\n%s;\n\n'
            '}  // namespace rex::cvar::text\n' % (len(names), len(ONE), quoted(text), quoted(ranks)))


def main():
    texts = descriptions()
    print('%d settings, %d bytes of descriptions' % (len(texts), sum(len(t.encode('utf-8')) + 1 for t in texts.values())))
    names = learn(list(texts.values()) + made_texts())
    words = codes(names)
    size = 0
    for n, t in texts.items():
        p, _ = pack(t, words)
        size += len(p) + 1
        if unpack(p, names) != t:
            sys.exit('cvar_words: %s does not come back' % n)
    print('packed: %d bytes with %d words of %d bytes' % (size, len(names), sum(len(w) + 1 for w in names)))
    if '--write' in sys.argv:
        with open(os.path.join(ROOT, HEADER), 'w', encoding='utf-8', newline='\n') as f:
            f.write(header(names))


if __name__ == '__main__':
    main()
