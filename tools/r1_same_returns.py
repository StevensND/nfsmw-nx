#!/usr/bin/env python3
"""Game-code idea 99 (renut-ultimate, 2026-12-09; docs/game-code-ideas.md): a copy's returns no longer write back
r1 where the context still holds the value.

A copy takes r1 into its local at entry (`PPCRegister l_r1 = ctx.r1;`), moves it in its prologue and epilogue as the
guest code does, and writes it back at every return (`ctx.r1 = l_r1;`: a fifth of the hot copies' write-backs). When the
copy writes ctx.r1 nowhere else (no real call hands it over, no member in the context form takes it, nothing else
stores it) the context still holds the entry value at a return, and when the function preserves r1 (the strict proof,
out/cpu_aggressive_proofs/strict/r1_preserve.json: r1 at every exit is r1 at entry) the local holds that value too: the
write-back stores what is there. 221 of the hot copies had no real call and wrote r1 back at 315 returns.

Per header of app/generated/hot: the root's running form (f_sub_<root>), when the root is in the proof's list, makes no
real call (`if (s.Open())`), calls no hand native, and no line of the header outside the root's return write-backs
writes ctx.r1, loses those write-backs. The original statements' form (o_sub_) keeps them; the guard compares the two.
The copies are made again by tools/localize_native.py at each run, so there is nothing to restore.
RENUT_R1_SAME_RETURNS=0: nothing.

    python tools/r1_same_returns.py --hot app/generated/hot [--proof out/cpu_aggressive_proofs/strict/r1_preserve.json]
"""
import argparse
import glob
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ON = os.environ.get('RENUT_R1_SAME_RETURNS', '1') != '0'
WRITE = re.compile(r'\bctx\.r1(?:\.\w+)?\s*=(?!=)')
RETURN_WB = 'ctx.r1 = l_r1; '
CALL_IN_LINE = re.compile(r'\bf_sub_[0-9A-F]{8}\(|\b(?:__imp__)?sub_[0-9A-F]{8}\(ctx|REX_CALL|Native\(|__imp__\w+\(ctx')
RETURN_GROUP = re.compile(r'\{ (?:ctx\.\w+ = l_\w+; )*ctx\.r1 = l_r1; (?:ctx\.\w+ = l_\w+; )*(?:REX_CARD_FLUSH\(\); )?'
                          r'return; \}')
TRAILING_WB = re.compile(r'^\t(?:ctx\.\w+ = l_\w+;\s*)+$')
HANDOVER_REFUSED = [0]  # (roots left alone: an r1 write-back that is not a return's)


def running_form(text, rid):
    """(start, end) of the root's running form's body in the header text, or None."""
    m = re.search(r'static void f_sub_%s\(PPCContext& __restrict ctx, uint8_t\* base, \[\[maybe_unused\]\] S& s\) \{\n'
                  % rid, text)
    if not m:
        return None
    end = text.find('\n}\n', m.end())
    return (m.end(), end) if end >= 0 else None


def process(text, rid, preserving):
    """The header text with the root's r1 write-backs left out where they store the value ctx.r1 holds; the number."""
    if 'sub_%s' % rid not in preserving:
        return text, 0
    span = running_form(text, rid)
    if span is None:
        return text, 0
    body = text[span[0]:span[1]]
    if 'if (s.Open())' in body or 'banjo::hand::' in body:
        return text, 0
    # The trailing write-back at the body's end (`\tctx.r1 = l_r1; ctx.r3 = l_r3;`) and the return blocks' ones.
    n = body.count('ctx.r1 = l_r1;')
    if not n:
        return text, 0
    outside = text[:span[0]] + text[span[1]:]
    # (The original statements' forms, o_sub_*, write ctx.r1 themselves: they run only in the guard's comparison, on
    # their own, never inside this running form.)
    outside = re.sub(r'static void o_sub_[0-9A-F]{8}\([^)]*\) \{\n.*?\n\}\n', '', outside + '\n', flags=re.S)
    if WRITE.search(outside) or len(WRITE.findall(body)) != n:
        return text, 0  # something else writes ctx.r1 (a member's return, a hand-over, a temporary)
    # (2026-12-10, found by the batch's guarded run b4verify, sub_82536F90's copy: a hand-over before a member called in
    # the context form is `ctx.r1 = l_r1;` too, and it was taken away with the returns', so the member read a stale
    # ctx.r1 and stored below the wrong stack pointer; and with r1 handed over anywhere, ctx.r1 no longer holds the
    # entry value at a return. Every one must be a return's write-back (a `{ ... return; }` with no call in it) or the
    # body's trailing write-back, else nothing is done.)
    lines = body.split('\n')
    for k, l in enumerate(lines):
        if 'ctx.r1 = l_r1;' not in l:
            continue
        trailing = TRAILING_WB.match(l) and all(x.strip() in ('', 'REX_CARD_FLUSH();') for x in lines[k + 1:])
        if CALL_IN_LINE.search(l) or not (RETURN_GROUP.search(l) or trailing):
            HANDOVER_REFUSED[0] += 1
            return text, 0
    body = body.replace(RETURN_WB, '').replace('ctx.r1 = l_r1;', '')
    return text[:span[0]] + body + text[span[1]:], n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--hot', required=True)
    ap.add_argument('--proof', default=os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'strict', 'r1_preserve.json'))
    a = ap.parse_args()
    if not ON:
        print('r1_same_returns: OFF (game-code idea 99)')
        return
    try:
        preserving = set(json.load(open(a.proof)).get('preserving', ()))
    except (OSError, ValueError) as e:
        print('r1_same_returns: no strict r1 proof (%s): nothing done' % e)
        return
    total = headers = 0
    for path in sorted(glob.glob(os.path.join(a.hot, 'n_*.h'))):
        rid = os.path.basename(path)[2:-2]
        text = open(path, encoding='utf-8').read()
        new, n = process(text, rid, preserving)
        if n:
            open(path, 'w', encoding='utf-8', newline='\n').write(new)
            total += n
            headers += 1
    print('r1_same_returns: %d r1 write-backs left out at the returns of %d copies (the context still holds r1; game-code '
          'idea 99)' % (total, headers))


if __name__ == '__main__':
    main()
