#!/usr/bin/env python3
"""Port 1566 (memory round 3, 2026-12-27): functions that GCC takes for cold because they always call a [[gnu::cold]] one.

GCC's rule (since 8): a block that calls a cold function is never run, nor is one that only leads to such a block. So a function that calls a
cold one on every path is cold itself: its code goes to .text.unlikely, compiled for size, nothing inlined into it, no loop aligned; and so do
the functions only it calls. That is right for a report, and wrong for a thread's loop whose set-up was moved into a [[gnu::cold]] function: the
loops of the trail helper, the run-ahead helper, the command stage and the display thread were in .text.unlikely in build HC7.

    python tools/cold_callers.py                             the sources: calls of a cold function no condition stands before
    python tools/cold_callers.py --nm map.nm --log PROFILE   a build's profile: samples in functions that lie whole in .text.unlikely
                                                             (--nm: tools/hot_data_carry.py --nm's listing of a link's map)

    python tools/cold_callers.py --nm map.nm --log PROFILE --hand app/src/cpu/hot/hand.txt [--mark]
                                                             port 1567: the hand-written natives whose generated copy (cold, for the
                                                             calls the native declines) runs in play; --mark writes the word runs into
                                                             their lines, and tools/localize_native.py then compiles the copy as hot code

A set-up function that every run of its caller goes through gets [[gnu::noinline]] alone. A caller that is rare itself says so (gnu::cold on it) or
stands in ALLOWED.
"""
import argparse
import bisect
import collections
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FOLDERS = ('app/src', 'sdk/src', 'sdk/include', 'app/thirdparty/plume')
# Run seldom, whatever GCC makes of them: the menu, a report, a first use, a failure.
ALLOWED = {'GameMenuSettingsRows', 'GameMenuCurrentRaw', 'Open', 'BeginClose', 'InstalledPackageOk', 'PackageAvailable', 'TraceFrameBoundary',
           'SaveShaderCache', 'OnRenderThreadStart', 'OnPrebuildWorkerStart', 'ConfigureRuntime', 'Init', 'Initialize', 'InstalledShaderTable', 'UnpackGlsl', 'Enqueue',
           'SnapshotDeltasNewFrame', 'HeaderSeqFrame', 'LogAt', 'Append', 'AppendBytes', 'AppendVarargs', 'WaitArmed', 'resolveUnboundDepth',
           'CachedProgramEnds', 'BoolSpecMask'}
# A switch read for the first time (RENUT_SWITCH_HOT's second function): what calls one of these is rare by its making.
ASKS = {'DrawSwitchFill', 'UltLate'}


def plain(text):
    """The text without comments and strings, each line where it was."""
    text = re.sub(r'//[^\n]*|/\*.*?\*/', lambda m: re.sub(r'[^\n]', '', m[0]), text, flags=re.S)
    text = re.sub(r'(?m)^[ \t]*#(?:[^\n\\]|\\[^\n]|\\\n)*', lambda m: re.sub(r'[^\n]', '', m[0]), text)
    return re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)


def cold_names(text):
    return {m[2] for m in re.finditer(r'\[\[[^\]]*gnu::cold[^\]]*\]\]([^;{(]*?)([A-Za-z_~]\w*)\s*\(', text)}


CALL = re.compile(r'(?:if\s*\(\s*!?\s*|\(void\)\s*|return\s+|(?:const\s+)?[\w:<>*&]+[\s*&]+\w+\s*=\s*)?(?:[\w:]*::)?([A-Za-z_]\w*)\s*\(')
HEAD = re.compile(r'([A-Za-z_~][\w:~]*)\s*\([^;{}]*\)\s*(?:const|noexcept|override|final|->\s*[\w:<>*&\s]+|\s)*$', re.S)


def callers(text, cold):
    """(line, caller, cold function) for each call at the outermost level of a body with no condition, loop or return before it."""
    out, line, start, stack = [], 1, 0, []
    for at in re.finditer(r'[\n{};]', text):
        i, c = at.start(), at[0]
        if c == '\n':
            line += 1
        elif c == '{':
            head = text[start:i].strip()
            m = HEAD.search(head[-600:])
            if m and head.count('(') == head.count(')') and m[1] not in ('if', 'for', 'while', 'switch', 'catch', 'return') and not any(s[0] for s in stack):
                rare = re.search(r'gnu::cold|noreturn', head) or m[1].split('::')[-1] in ALLOWED or m[1].endswith(('_slow_', '_late_'))
                stack.append([None if rare else m[1], True])
            else:
                if stack and stack[-1][0] and stack[-1][1]:  # (what an if's or a loop's own condition calls comes first)
                    look(text[start:i], stack[-1], cold, out, line)
                    if not head or head.endswith((')', 'else', 'do', ':')):  # (a block; the braces of 'Event own{}' are none)
                        stack[-1][1] = False
                stack.append([None, False])
            start = i + 1
        elif c == '}':
            if stack:
                stack.pop()
            start = i + 1
        elif c == ';':
            if stack and stack[-1][0] and stack[-1][1]:
                look(text[start:i], stack[-1], cold, out, line)
            start = i + 1
    return out


def look(statement, body, cold, out, line):
    s = statement.strip()
    m = CALL.match(s)
    if m and m[1] in cold and m[1] not in ASKS and m[1] != body[0].split('::')[-1]:
        out.append((line, body[0], m[1]))
        body[1] = False
    elif re.match(r'(if|for|while|switch|do|return|else|case|goto)\b', s) or '?' in s:
        body[1] = False


def sources(root):
    texts = {}
    for d in FOLDERS:
        for p, _, fs in os.walk(os.path.join(root, d)):
            for f in fs:
                if f.endswith(('.cpp', '.h')) and 'generated' not in p:
                    texts[os.path.relpath(os.path.join(p, f), root).replace('\\', '/')] = plain(open(os.path.join(p, f), encoding='utf-8', errors='replace').read())
    shared = set().union(*(cold_names(t) for f, t in texts.items() if f.endswith('.h')))
    found = []
    for f, t in sorted(texts.items()):
        cold = cold_names(t) | shared
        found += [(f,) + x for x in callers(t, cold)] if cold else []
    return found


COPY = re.compile(r'n_\w+?L?\d*f_(sub_[0-9A-F]{8})')
GUEST = re.compile(r'sub_[0-9A-F]{8}')


def copies_that_run(samples, least=5, share=0.001):
    """{sub_X: samples} of the copies behind natives with at least this share of the game's own samples; samples: {mangled name: n}."""
    total = sum(n for name, n in samples.items() if GUEST.search(name))
    c = collections.Counter()
    for name, n in samples.items():
        m = COPY.search(name)
        if m:
            c[m[1]] += n
    return {f: n for f, n in c.items() if n >= least and n >= share * total}, total


def hand_lines(text, run):
    """hand.txt with the word runs in the lines of these functions; and the (function, had the word) it has a line for."""
    out, seen = [], []
    for l in text.split('\n'):
        body, sharp, note = l.partition('#')
        q = body.split()
        name = '' if not q else 'sub_' + q[0].upper() if re.fullmatch('[0-9A-Fa-f]{8}', q[0]) else q[0]
        if name in run and 'prefetch' not in q:
            seen.append((name, 'runs' in q))
            if 'runs' not in q:
                body = body.rstrip() + ' runs' + (body[len(body.rstrip()):] or ('   ' if sharp else ''))
        out.append(body + sharp + note)
    return '\n'.join(out), seen


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--nm')
    ap.add_argument('--log', action='append', default=[])
    ap.add_argument('--hand')
    ap.add_argument('--mark', action='store_true')
    a = ap.parse_args()
    if not a.nm:
        found = sources(os.path.join(HERE, '..'))
        for f, line, who, what in found:
            print('%s:%d: %s always calls %s, which is cold' % (f, line, who, what))
        print('cold_callers: %d' % len(found))
        sys.exit(bool(found))
    sys.path.insert(0, HERE)
    import hot_data
    functions = hot_data.functions(a.nm)
    starts, names = [f[0] for f in functions], {f[2] for f in functions}
    if a.hand:
        c = collections.Counter()
        for pcs in hot_data.samples(a.log).values():
            for p, n in pcs.items():
                c[functions[bisect.bisect_right(starts, p) - 1][2]] += n
        run, total = copies_that_run(c)
        with open(a.hand, encoding='utf-8', newline='') as f:
            text = f.read()
        after, seen = hand_lines(text, run)
        for name, had in seen:
            print('%s: its copy has %d of the game\'s %d samples%s' % (name, run[name], total, ' (runs already)' if had else ''))
        print('%d natives whose copy runs in play, %d not marked' % (len(seen), sum(not had for _, had in seen)))
        if a.mark and after != text:
            with open(a.hand, 'w', encoding='utf-8', newline='') as f:
                f.write(after)
        return
    for thread, pcs in hot_data.samples(a.log).items():
        c = collections.Counter()
        for p, n in pcs.items():
            c[functions[bisect.bisect_right(starts, p) - 1][2]] += n
        total = sum(c.values())
        for name, n in c.most_common():
            if name.startswith('unlikely.') and name[9:] not in names and n * 500 >= total:
                print('%5.1f %% of "%s" (%d samples) in %s' % (100.0 * n / total, thread, n, name[9:]))


if __name__ == '__main__':
    main()
