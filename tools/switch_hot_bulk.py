#!/usr/bin/env python3
"""banjo-nx (2026-10-22): which recompiled game functions to localize in bulk, from console profiles.

The method is bejeweled3-nx's (D:/peggle 2/bejeweled3-nx/docs/optimising-functions.md, "Bulk localization"): every
function that still runs as generated code and has at least --min-samples console-profile samples (all threads)
becomes a localized copy (tools/localize_native.py --bulk), except
  - tiny leaves: at most --tiny guest instructions and no call (the generator already inlines them into their callers,
    and a hook made one slower in bejeweled3-nx);
  - small functions, sasrt-nx (2026-11-10, port 78; its idea 30): fewer than --min-instructions (40) guest instructions,
    unless they have at least --small-keep-samples (50) samples. Behind its hook a small copy's callers no longer
    inline it and every call hands the registers over: SASRT's copies under 40 instructions cost +188 % against the
    generated code. --merge takes the list's own such lines out too; --min-instructions 0 restores the old selection;
  - functions the copy tool refuses (atomics, the global lock, setjmp, host calls inside: localize_native.fits());
  - anything an app or SDK source mentions (their own hooks: localize_native.Hooks);
  - the functions of localized.txt and hand.txt (already natives).

Input: one or more "PROFILE ELF" pairs: logs/rex/rex_profile.log of a console run (SDK stack sampling, "pc
image+0x... xN" per thread every 10 s) and the ELF of the NRO that wrote it (builds/<package>/renut_<md5>.elf). A
generated function shows in the ELF as sub_XXXXXXXX (and __imp__sub_XXXXXXXX at the same address); a hooked one as
two addresses (the hook, and __imp__ the original).
sasrt-nx (2026-11-11, port 81; machine copies in place): a copy in place of its
generated function (CMake SASRT_HOT_IN_PLACE, the Switch's default) shows as sub_XXXXXXXX alone (the original is
dropped); its record, banjo::hot::g_in_place_XXXXXXXX, says it is a copy. Where LTO inlined a copy into a caller, its
samples are the caller's.

  python tools/switch_hot_bulk.py PROFILE ELF [PROFILE ELF ...] [--from-report N] [--top 40]
  python tools/switch_hot_bulk.py PROFILE ELF ... --write app/src/cpu/hot/localized_bulk.txt [--min-samples 3]
                                    [--merge] [--min-instructions 40 --small-keep-samples 50]
"""
import argparse
import bisect
import collections
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

WIN = re.compile(r'^==== ([0-9.]+) s \| mode: (\w+) \| game ([0-9.]+) fps')
THREAD = re.compile(r'^-- thread (\d+) "([^"]*)": CPU ([0-9.]+)%')
PC = re.compile(r'^\s+[0-9.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)')
IN_PLACE = re.compile(r'banjo3hot\d+g_in_place_([0-9A-F]{8})E')  # port 81: _ZN5banjo3hot19g_in_place_823A9E80E
NM = next((p for p in (os.path.join(os.environ.get('DEVKITPRO', ''), 'devkitA64', 'bin', 'aarch64-none-elf-nm.exe'),
                       'C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe') if os.path.isfile(p)), 'aarch64-none-elf-nm')


def shown(path):
    """A profile's path for the list's header: relative to the repo, or whole when on another drive (blur-nx,
    2026-11-11: the emulator runs' folders are on C:, the repo on D:, and relpath refuses that)."""
    try:
        return os.path.relpath(path, ROOT).replace('\\', '/')
    except ValueError:
        return os.path.abspath(path).replace('\\', '/')


def symbols(elf):
    out = subprocess.run([NM, '-n', '--defined-only', elf], check=True, capture_output=True, text=True,
                         errors='replace').stdout
    starts, names = [], []
    by_name = {}
    in_place = set()  # port 81: the copies in place (their records)
    for line in out.splitlines():
        p = line.split(' ', 2)
        r = IN_PLACE.search(p[2]) if len(p) == 3 else None
        if r:
            in_place.add('sub_' + r.group(1))
        if len(p) != 3 or p[1] not in 'TtWw':
            continue
        a = int(p[0], 16)
        by_name.setdefault(p[2], a)
        if starts and starts[-1] == a:
            # Several names at one address: a generated function's sub_X and __imp__sub_X. Keep the plain one.
            if names[-1].startswith('__imp__sub_') and p[2].startswith('sub_'):
                names[-1] = p[2]
            continue
        starts.append(a)
        names.append(p[2])
    return starts, names, by_name, in_place


# Port 1050 (smwos-nx F7, 2026-12-26): what GCC adds to the name of a function's clone or split-off part. In an LTO build's profile the
# samples of `__imp__sub_X.constprop.0`, `sub_X.part.0`, `sub_X.cold` ... counted as host code, so hot functions were missing from the list.
CLONE = re.compile(r'(?:\.(?:constprop|part|isra|cold|lto_priv|localalias)(?:\.\d+)?)+$')


def demangled_kind(name, by_name, in_place=frozenset()):
    """('gen', 'sub_X') for generated code, ('hook', 'sub_X') for a hook's copy or original, ('host', name)."""
    name = CLONE.sub('', name)
    m = re.fullmatch(r'(?:__imp__)?(sub_[0-9A-F]{8})', name)
    if m:
        sub = m.group(1)
        if sub in by_name and '__imp__' + sub in by_name and by_name[sub] != by_name['__imp__' + sub]:
            return 'hooked', sub  # the function has a hook: these samples are in its original (cold) or the hook
        if sub in in_place:
            return 'copy', sub  # port 81: a copy in place of its generated function (no original left)
        return 'gen', sub
    m = re.search(r'banjo3hot\d+n_([0-9A-F]{8})', name)  # _ZN5banjo3hot10n_823A9E80...
    if m:
        return 'copy', 'sub_' + m.group(1)
    return 'host', name


def parse(profile, elf, from_report):
    starts, names, by_name, in_place = symbols(elf)
    per_func = collections.Counter()           # sub_X -> generated-code samples, all threads
    per_thread = collections.defaultdict(collections.Counter)  # thread name -> {(kind, name): samples}
    totals = collections.Counter()             # thread name -> samples
    report = 0
    thread = None
    for line in open(profile, encoding='utf-8', errors='replace'):
        if WIN.match(line):
            report += 1
            thread = None
            continue
        m = THREAD.match(line)
        if m:
            thread = re.sub(r'[0-9A-F]{8}$', '', m.group(2)) or '?'
            continue
        m = PC.match(line)
        if not m or thread is None or report <= from_report:
            continue
        off, n = int(m.group(1), 16), int(m.group(2))
        k = bisect.bisect_right(starts, off) - 1
        name = names[k] if k >= 0 else '?'
        kind, what = demangled_kind(name, by_name, in_place)
        totals[thread] += n
        per_thread[thread][(kind, what)] += n
        if kind == 'gen':
            per_func[what] += n
    return per_func, per_thread, totals


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('pairs', nargs='*', help='PROFILE ELF [PROFILE ELF ...]')
    # renut-ultimate (2026-12-09, game-code idea 24; docs/game-code-ideas.md): a PGO run's counts as a source too
    # (tools/pgo_activity.py: each function's arc activity from the .gcda files). A function with at least
    # --pgo-min-share of the run's activity is a candidate like one with --min-samples samples; a small one only from
    # --pgo-small-keep-share. Its line says its share ("PGO x.xxx %"), which --merge's prune reads.
    ap.add_argument('--pgo', action='append', default=[], help='a PGO profile folder (.gcda files)')
    ap.add_argument('--pgo-min-share', type=float, default=0.0005)
    ap.add_argument('--pgo-small-keep-share', type=float, default=0.005)
    # game-code idea 23: a function that calls a listed copy directly is a candidate from this lower share (the copy
    # then joins its closure: no call, no hand-over around it).
    ap.add_argument('--pgo-caller-share', type=float, default=0.0001)
    # game-code idea 27: with --merge, a listed copy with at least this share of a PGO run's activity whose closure
    # grows under four times the caps (localize_native.py: closure 6000 lines, a member's tree 1200) gets those caps on
    # its line (closure=24000 member=4800): its members inline instead of staying real calls. 0: off.
    ap.add_argument('--pgo-closure-share', type=float, default=0.0005)
    ap.add_argument('--from-report', type=int, default=0, help='skip the first N 10-s reports of each profile')
    ap.add_argument('--top', type=int, default=30)
    ap.add_argument('--threads', type=int, default=6, help='threads shown (the busiest)')
    ap.add_argument('--write', help='write the bulk list here (localize_native.py --bulk)')
    ap.add_argument('--merge', action='store_true', help='with --write: keep what the list has and add to it')
    ap.add_argument('--min-samples', type=float, default=3)
    ap.add_argument('--tiny', type=int, default=12, help='leaves of at most this many guest instructions stay out')
    # sasrt-nx (2026-11-10, port 78; its idea 30), from its runs cp3/cp4 against lat12: a small function as a copy loses.
    # Behind its hook its callers no longer inline it (LTO did) and every call hands the registers over: SASRT's copies of
    # fewer than 40 guest instructions cost 0.049 -> 0.142 samples a frame (+188 %), the larger ones less. They stay out
    # unless very hot; with --merge the list's own lines that break the rule are taken out too.
    ap.add_argument('--min-instructions', type=int, default=40,
                    help='functions of fewer guest instructions stay out (0: no limit, as before)')
    ap.add_argument('--small-keep-samples', type=int, default=50,
                    help='... unless they have at least this many console samples')
    a = ap.parse_args()
    if len(a.pairs) % 2 or not (a.pairs or a.pgo):
        ap.error('PROFILE ELF pairs (or --pgo)')
    per_func = collections.Counter()
    per_thread = collections.defaultdict(collections.Counter)
    totals = collections.Counter()
    for k in range(0, len(a.pairs), 2):
        f, t, s = parse(a.pairs[k], a.pairs[k + 1], a.from_report)
        per_func.update(f)
        for th, c in t.items():
            per_thread[th].update(c)
        totals.update(s)
    for th, n in totals.most_common(a.threads):
        kinds = collections.Counter()
        for (kind, _), c in per_thread[th].items():
            kinds[kind] += c
        print(f'== {th}: {n} samples: ' + ', '.join(f'{k} {100 * c / n:.1f}%' for k, c in kinds.most_common()))
        for (kind, what), c in per_thread[th].most_common(a.top):
            print(f'   {100 * c / n:5.2f}%  {c:6d}  {kind:6s} {what[:110]}')
    if not a.write:
        return

    import localize_native as ln
    index = ln.Index(ln.GEN)
    listed = [e[0] for e in ln.list_entries(ln.LIST)]
    hand = ln.hand_entries()
    hooks = ln.Hooks(listed)
    sizes = ln.addresses(ln.GEN)
    # The text this tool reads is the final tree; localize_native.py makes its copies before the late steps of
    # tools/post_codegen.py. Their forms are taken back here as they are there: store cards (REX_CARD(ea), in front of
    # raw vector stores and dcbz memsets) come after the copies (store_cards.py also marks the copies' stores).
    import store_cards

    def raw_ok(index, sub):
        for _, l in index.body(sub):
            l = store_cards.restore_text(l)
            if 'REX_RAW_ADDR(' in l and not (ln.RAW_VECTOR_STORE.match(l) or ln.RAW_MEMSET.match(l) or
                                             ln.RAW_LOAD.match(l) or
                                             (ln.ATOMICS and (ln.ATOMIC_LOAD.match(l) or ln.ATOMIC_CAS.match(l)))):
                # (sasrt-nx 2026-11-11, port 74; port 70's follow-up, sasrt-nx's 2026-11-10 audit finding 9: the
                # atomic forms localize_native.py copies since port 70 are not a raw guest access.)
                return False
        return True

    # The script interpreters' jump tables are threaded by switch_goto.py (a later step): a copy would undo that.
    post = open(os.path.join(ROOT, 'tools', 'post_codegen.py'), encoding='utf-8').read()
    threaded = set(re.findall(r'sub_[0-9A-F]{8}', post[post.find("tool('switch_goto.py'), '--gen', gen, '--thread'"):][:300]))
    rows, left = [], collections.Counter()
    # game-code idea 24: the PGO runs' shares, and the candidates they add (after the sampled ones, in their order).
    share = {}
    if a.pgo:
        import pgo_activity
        for d in a.pgo:
            act, matched, other = pgo_activity.activity(d, ln.GEN)
            total = sum(act.values()) or 1
            print(f'switch_hot_bulk: {d}: {matched} records of generated functions, {sum(1 for v in act.values() if v)} ran')
            for sub, v in act.items():
                share[sub] = max(share.get(sub, 0.0), v / total)
    candidates = [(sub, n) for sub, n in per_func.most_common() if n >= a.min_samples]
    sampled = {sub for sub, _ in candidates}
    candidates += [(sub, 0) for sub, v in sorted(share.items(), key=lambda kv: -kv[1])
                   if v >= a.pgo_min_share and sub not in sampled]
    # game-code idea 23: callers of the listed copies from --pgo-caller-share (the list's own and the samples' rows).
    if share:
        have_copy = set(listed) | {'sub_' + m.upper() for m in re.findall(
            r'^\s*([0-9A-Fa-f]{8})\b', open(a.write, encoding='utf-8').read() if a.write and os.path.isfile(a.write)
            else '', re.M)} | {sub for sub, _ in candidates}
        seen = {sub for sub, _ in candidates}
        candidates += [(sub, 0) for sub, v in sorted(share.items(), key=lambda kv: -kv[1])
                       if a.pgo_caller_share <= v < a.pgo_min_share and sub not in seen and sub in index.funcs
                       and any(c in have_copy for c in index.funcs[sub]['callees'])]
    for sub, n in candidates:
        pgo_big = share.get(sub, 0.0) >= a.pgo_small_keep_share  # (game-code idea 24: as --small-keep-samples)
        f = index.funcs.get(sub)
        why = None
        if f is None:
            why = 'not a generated function'
        elif sub in listed or sub in hand:
            why = 'already a native'
        elif not f['callees'] and not f['unknown'] and sizes.get(sub, (0, 4 * (a.tiny + 1)))[1] // 4 <= a.tiny:
            why = 'tiny leaf'
        elif (a.min_instructions and sizes.get(sub, (0, 0))[1] // 4 < a.min_instructions and n < a.small_keep_samples
              and not pgo_big):
            why = f'small (under {a.min_instructions} instructions: its callers inline it)'  # port 78, its idea 30
        elif hooks.replaced(sub):
            why = 'an app or SDK source mentions it'
        elif sub in threaded:
            why = 'threaded dispatch (switch_goto.py)'
        elif (a.min_instructions and sizes.get(sub, (0, 0))[1] // 4 < a.min_instructions
              and n < a.small_keep_samples and not pgo_big):
            why = f'small (idea 30: under {a.min_instructions} instructions, under {a.small_keep_samples:g} samples)'
        else:
            why = ln.fits(index, hooks, sub)
            if why == 'raw guest access' and raw_ok(index, sub):
                why = None
        if why:
            left[why.split(':')[0][:40]] += 1
            continue
        rows.append((sub, n, sizes.get(sub, (0, 0))[1] // 4, len(f['callees'])))
    lines = ['# banjo-nx: the bulk list of localized copies (tools/localize_native.py --bulk; their hooks go into the',
             '# shard files app/generated/hot/banjo_hot_bulk_<k>.inc). GENERATED by tools/switch_hot_bulk.py from the console',
             '# profiles ' + ', '.join(shown(a.pairs[k]) for k in range(0, len(a.pairs), 2)),
             f'# (every function still in generated code with at least {a.min_samples:g} samples, all threads; tiny leaves of',
             f'# {a.tiny} instructions or fewer, refused forms and app-mentioned addresses left out). Edit by hand freely: a',
             '# line is "<address> <what>".', '']
    if a.min_instructions:  # port 78, its idea 30
        lines.insert(-1, f'# Functions of fewer than {a.min_instructions} instructions left out too, unless they have '
                         f'{a.small_keep_samples} samples or more.')
    # katamari-nx (2026-11-02): --merge keeps the list's own lines and adds to them. A profile lists only what its build
    # still ran as generated code, so a function a build had already copied is not among its rows: without --merge,
    # remaking the list from later profiles drops it.
    kept = []
    if a.merge and os.path.isfile(a.write):
        kept = open(a.write, encoding='utf-8').read().split('\n')
        lines = [l for l in kept if l.strip()]
        # sasrt-nx (2026-11-10, port 78; its idea 30): the list's own small lines out too (their size and samples are on
        # the line).
        if a.min_instructions:
            pruned = []
            for l in lines:
                m = re.match(r'\s*([0-9A-Fa-f]{8}) (\d+) console samples, (\d+) instructions', l)
                pg = re.search(r'PGO ([0-9.]+) %', l)  # game-code idea 24: a PGO share keeps it as samples do
                if (m and int(m.group(3)) < a.min_instructions and int(m.group(2)) < a.small_keep_samples
                        and not (pg and float(pg.group(1)) / 100 >= a.pgo_small_keep_share)):
                    left['small, taken out of the list'] += 1
                    continue
                pruned.append(l)
            lines = pruned
        # (sasrt-nx's 2026-11-10 audit, finding 5: what the list still has after the prune, so a pruned function the
        # profiles now find hot enough comes back.)
        have = {m.group(1).upper() for l in lines for m in [re.match(r'\s*([0-9A-Fa-f]{8})\b', l)] if m}
        # blur-nx (2026-11-13): '# out: XXXXXXXX reason' lines keep a function out for good (a copy the guard found
        # different, or one that must not be copied): the profiles would otherwise add it back at the next refresh.
        out = {m.group(1).upper() for l in lines for m in [re.match(r'#\s*out:\s*([0-9A-Fa-f]{8})\b', l)] if m}
        left['kept out by a "# out:" line'] += sum(1 for r in rows if r[0][4:].upper() in out)
        rows = [r for r in rows if r[0][4:].upper() not in have and r[0][4:].upper() not in out]
    if a.pgo and any(share.get(r[0]) for r in rows):
        small = (f'; under {a.min_instructions} instructions from {100 * a.pgo_small_keep_share:g} %'
                 if a.min_instructions else '')
        lines.append(f'# game-code ideas 24 and 23 (2026-12-09): from the PGO counts of '
                     f'{", ".join(shown(d) for d in a.pgo)} as well (at least {100 * a.pgo_min_share:g} % of the arc '
                     f'activity{small}; a caller of a listed copy from {100 * a.pgo_caller_share:g} %).')
    # game-code idea 27: bigger closures for the busiest copies (their own lines, the options after the address).
    if a.merge and share and a.pgo_closure_share > 0:
        grown = 0
        for k, l in enumerate(lines):
            m = re.match(r'([0-9A-Fa-f]{8}) (.*)$', l)
            if not m or re.match(r'(off|key|closure|member|inline)\b', m.group(2)):
                continue
            sub = 'sub_' + m.group(1).upper()
            if share.get(sub, 0.0) < a.pgo_closure_share or sub not in index.funcs:
                continue
            try:
                small, _ = ln.closure_of(index, hooks, sub, 6000, 1200)
                big, _ = ln.closure_of(index, hooks, sub, 24000, 4800)
            except Exception:  # (a function the closure walk cannot take: its line stays as it is)
                continue
            if len(big) > len(small):
                lines[k] = f'{m.group(1)} closure=24000 member=4800 {m.group(2)}'
                grown += 1
        print(f'switch_hot_bulk: {grown} copies take bigger closures (game-code idea 27)')
    for sub, n, ins, calls in rows:
        pgo = f', PGO {100 * share[sub]:.3f} % of the arc activity' if share.get(sub) else ''
        lines.append(f'{sub[4:]} {n} console samples, {ins} instructions, {calls} direct callees{pgo}')
    open(a.write, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
    print(f'{len(rows)} functions {"added to" if a.merge else "written to"} {a.write}; left out: ' +
          ', '.join(f'{k} {v}' for k, v in left.most_common()))


if __name__ == '__main__':
    main()
