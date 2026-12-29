#!/usr/bin/env python3
"""Port 2012 (splatterhouse-nx, 2026-12-25): the table of a run that took settings in turn.

  python tools/gpu_bench.py LOG [--top 6] [--base base]

The run: renut_gpu_profile = true and, for example,
  renut_diag_bench_cycle = "base,set:renut_texture_aniso=0,base,aa:off"      ("base" before and after each setting: the list goes round)
Each phase holds renut_diag_bench_cycle_reports GPU profile reports; the first of a phase has frames of two and is dropped. A phase is
compared with the base phases right before and after it, so a scene that drifts is no gain; how far apart those two are is the noise, and a
difference within it is none. Bases over 15 % apart: the scene moved. Lines without a base phase on both sides give no verdict."""
import argparse
import re
import statistics as st
import sys

REPORT = re.compile(r'GPU profile: ([0-9.]+) ms per frame over (\d+) frames \[cycle ([^\]]+)\]')
ITEM = re.compile(r'^\s+([0-9.]+) ms  (.*?)(?:  [(\[].*)?$')


def read(lines):
    """[(phase, ms a frame, {kind of work: ms a frame})], the phases as they came"""
    runs, cur = [], None
    for line in lines:
        m = REPORT.search(line)
        if m:
            if not runs or runs[-1][0] != m[3]:
                runs.append((m[3], []))
            cur = {}
            runs[-1][1].append((float(m[1]), int(m[2]), cur))
            continue
        m = ITEM.match(line.rstrip('\r\n')) if cur is not None else None
        if m:
            cur[m[2]] = cur.get(m[2], 0.0) + float(m[1])
        else:
            cur = None
    out = []
    for name, reports in runs:
        reports = [r for r in reports[1:] if r[1] > 0]
        n = sum(r[1] for r in reports)
        if not n:
            out.append((name, None, {}))  # (kept: the phases on either side of it are not neighbours)
            continue
        items = {}
        for ms, frames, it in reports:
            for k, v in it.items():
                items[k] = items.get(k, 0.0) + v * frames / n
        out.append((name, sum(r[0] * r[1] for r in reports) / n, items))
    return out


def compare(phases, base='base'):
    """{phase: [(base ms, ms, noise or None, {kind: ms more than the base})]}"""
    res = {}
    for i, (name, ms, items) in enumerate(phases):
        if name == base or ms is None:
            continue
        near = [phases[j] for j in (i - 1, i + 1) if 0 <= j < len(phases) and phases[j][0] == base and phases[j][1] is not None]
        if not near:
            continue
        keys = set(items).union(*(p[2] for p in near))
        res.setdefault(name, []).append((st.mean(p[1] for p in near), ms, abs(near[0][1] - near[1][1]) if len(near) == 2 else None,
                                         {k: items.get(k, 0.0) - st.mean(p[2].get(k, 0.0) for p in near) for k in keys}))
    return res


def verdict(rows):
    """(base ms, ms, noise, words)"""
    whole = [r for r in rows if r[2] is not None]
    rows = whole or rows
    base, ms = st.mean(r[0] for r in rows), st.mean(r[1] for r in rows)
    if not whole:
        return base, ms, None, 'no base on both sides: cannot tell'
    noise = max(r[2] for r in rows)
    if noise > 0.15 * base:
        return base, ms, noise, 'the scene moved: again'
    if abs(base - ms) <= max(noise, 0.05):
        return base, ms, noise, 'no real difference'
    return base, ms, noise, 'faster' if ms < base else 'SLOWER'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--top', type=int, default=6, help='kinds of work shown for each setting')
    ap.add_argument('--base', default='base', help='the phase the others are compared with')
    a = ap.parse_args()
    res = compare(read(open(a.log, encoding='utf-8', errors='replace')), a.base)
    if not res:
        sys.exit(f'gpu_bench: no phase beside a "{a.base}" in this log (renut_diag_bench_cycle and renut_gpu_profile, some minutes in one place)')
    print(f'{"setting":38} {"base":>8} {"with it":>8} {"saves":>8} {"noise":>7}  verdict')
    for name, rows in res.items():
        base, ms, noise, words = verdict(rows)
        print(f'{name:38} {base:8.3f} {ms:8.3f} {base - ms:8.3f} {"-" if noise is None else format(noise, ".3f"):>7}  {words}')
        total = {}
        for r in rows:
            for k, v in r[3].items():
                total[k] = total.get(k, 0.0) + v / len(rows)
        for k, v in sorted(total.items(), key=lambda t: -abs(t[1]))[:a.top]:
            if abs(v) >= 0.05:
                print(f'    {v:+8.3f} ms  {k}')


if __name__ == '__main__':
    main()
