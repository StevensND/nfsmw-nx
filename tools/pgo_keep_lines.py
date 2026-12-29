#!/usr/bin/env python3
"""Port 1054 (BAO-NX, 2026-12-23): keep the line numbers a PGO profile was recorded with.

GCC finds a function's counts by its name and the line it starts at (tools/pgo_profile_check.py counts the ones it lost): a line added above
drops the counts of every function below it, and the build says nothing. (BAO-NX: about forty added lines cost 98 functions of
plume_deko3d.cpp and 56 of pipeline.cpp their counts.) This writes a `#line N` behind each change that moved the lines, N the number the
next line had in the recorded commit. Between two recordings only:

    python tools/pgo_keep_lines.py RECORDED_COMMIT FILE ...     put the marks in (its own old ones are taken out first)
    python tools/pgo_keep_lines.py --remove FILE ...            take them out: before a new recording, and before the files are edited for good

The commit is the one the profile was recorded from. A changed function's own counts are lost whatever its line (its control-flow
checksum differs). Line numbers in warnings, asserts and backtraces are the recorded ones while the marks are in. A mark never lands inside
a comment, a macro's continued line, a raw string or an open bracket: it waits for the next line that can take it.
"""
import difflib
import re
import subprocess
import sys

MARK = b'  // PGO: the recorded line (tools/pgo_keep_lines.py)'
TOKEN = re.compile(rb'//[^\n]*|/\*|\*/|(?:u8|[uUL])?R"([^\s()\\"]{0,16})\(|"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|[()\[\]]')


def open_lines(lines):
    """For each line: True when a directive must not stand in front of it."""
    out, depth, comment, raw, joined = [], 0, False, None, False
    for line in lines:
        out.append(bool(depth > 0 or comment or raw or joined))
        joined = line.endswith(b'\\')
        if not (comment or raw or depth) and line.lstrip().startswith(b'#'):  # (a macro's own brackets need not match)
            continue
        at = 0
        while at < len(line):
            if raw:
                end = line.find(raw, at)
                if end < 0:
                    break
                at, raw = end + len(raw), None
                continue
            if comment:
                end = line.find(b'*/', at)
                if end < 0:
                    break
                at, comment = end + 2, False
                continue
            m = TOKEN.search(line, at)
            if not m:
                break
            t, at = m.group(0), m.end()
            if t == b'/*':
                comment = True
            elif m.group(1) is not None:
                raw = b')' + m.group(1) + b'"'
            elif t in (b'(', b'['):
                depth += 1
            elif t in (b')', b']'):
                depth = max(0, depth - 1)
    return out


def marked(old, new):
    """(new's lines with the marks, how many, changes that found no place for one)"""
    out, marks, left, shift = [], 0, 0, 0
    unsafe = open_lines(new)
    for tag, i1, _, j1, j2 in difflib.SequenceMatcher(None, old, new, autojunk=False).get_opcodes():
        if tag == 'equal' and i1 - j1 != shift:
            at = next((j for j in range(j1, j2) if not unsafe[j]), None)
            if at is None:
                left += 1
            else:
                out += new[j1:at]
                out.append(b'#line %d' % (i1 + 1 + at - j1) + MARK)
                marks, shift, j1 = marks + 1, i1 - j1, at
        out += new[j1:j2]
    return out, marks, left


def main():
    if len(sys.argv) < 3 or sys.argv[1] in ('-h', '--help'):
        sys.exit(__doc__)
    for path in sys.argv[2:]:
        raw = open(path, 'rb').read()
        nl = b'\r\n' if b'\r\n' in raw else b'\n'
        new = [x for x in raw.replace(b'\r\n', b'\n').split(b'\n') if not x.endswith(MARK)]
        if sys.argv[1] == '--remove':
            out, marks, left = new, 0, 0
        else:
            shown = subprocess.run(['git', 'show', '%s:./%s' % (sys.argv[1], path.replace('\\', '/').rpartition('/')[2])],
                                   cwd=path.replace('\\', '/').rpartition('/')[0] or '.', capture_output=True)
            if shown.returncode:
                sys.exit('%s: not in %s: %s' % (path, sys.argv[1], shown.stderr.decode(errors='replace').strip()))
            out, marks, left = marked(shown.stdout.replace(b'\r\n', b'\n').split(b'\n'), new)
        done = nl.join(out)
        if done != raw:
            open(path, 'wb').write(done)
        print('%s: %d marks%s' % (path, marks, ', %d changes without a place for one' % left if left else ''))


if __name__ == '__main__':
    main()
