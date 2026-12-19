#!/usr/bin/env python3
"""pgr4-nx (2026-12-10): plans and writes tools/switch/renut_switch.ld, the render thread's hot functions pinned in
the A57's L1 instruction cache (RENUT_PIN_HOT_CODE in app/CMakeLists.txt; docs/render-thread-emulation-plan.md, "The hot
code pinned").

The cache: 48 KB, three ways of 16 KB, 64-byte lines (256 sets). A layout (LAYOUTS) is a list of units, each one
function or a pack of them (in order, each at a 64-byte line); each unit starts at ALIGN(16 KB) + its phase. The
phases come from console runs' render-thread samples (the profiler's rex_profile.log, the reports where the render
thread was busy): a function's sampled lines, placed at a phase, land in set (phase / 64 + line) % 256; the cost is the
samples of the lines past the three heaviest in each set (the lines that keep missing). A random-restart local search
picks the phases. The samples must come from the build named by --elf (same code; its placement does not matter).

  python tools/switch/pin_plan.py --elf out/elf/renut_eNNN.elf --profile RUN/rex_profile.log [--profile ...]
      (or an --elf for each --profile: builds of the same code, their samples pooled)
      [--layout 12] [--seed 1] [--write]   (--write: tools/switch/renut_switch.ld from libnx's switch.ld and the plan)
      [--phases P1,P2,...]                 (score given phases instead of searching; with --write, write them)
      [--target-elf BUILD.elf]             (the pack members' sizes from the build to be linked)
  python tools/switch/pin_plan.py --elf BUILD.elf --target-elf BUILD.elf --layout 12 --phases ... --write
      (no --profile: the given phases written with BUILD.elf's sizes, nothing scored; the base's default plan)
"""
import argparse
import collections
import os
import random
import re
import subprocess
import sys

DEVKITPRO = os.environ.get('DEVKITPRO', 'C:/devkitPro')
if not os.path.isdir(DEVKITPRO + '/libnx'):  # (an MSYS-style /opt/devkitpro from a Git Bash or MSYS2 shell)
    DEVKITPRO = 'C:/devkitPro'
BIN = DEVKITPRO + '/devkitA64/bin/aarch64-none-elf-'
HERE = os.path.dirname(os.path.abspath(__file__))
SETS, WAYS, LINE, WAY = 256, 3, 64, 16384

# The functions by name (mangled-name prefixes: the length-prefixed names keep them exact; memcpy, memset and memcmp
# are newlib's, libg.a).
F = {
    'FastDrawLocked': '_ZN5renut3gpu12_GLOBAL__N_1L14FastDrawLockedEPKhRKNS0_8DrawCallEPKNS0_15ReplayConstantsE',
    'WholeGeometryTry': '_ZN5renut3gpu12_GLOBAL__N_1L16WholeGeometryTry',
    'FillTextures': '_ZN5renut3gpu12_GLOBAL__N_1L12FillTextures',
    'DeviceForDraw': '_ZN5renut3gpu12_GLOBAL__N_1L13DeviceForDraw',
    'PushFloatConstantsGroups': '_ZN5renut3gpu12_GLOBAL__N_1L24PushFloatConstantsGroups',
    'DrawStateLockedInner': '_ZN5renut3gpu20DrawStateLockedInner',
    'RunRingDraws': '_ZN5renut3gpu13render_thread12_GLOBAL__N_1L12RunRingDrawsEPv',
    'RunCaptureItem': '_ZN5renut3gpu12_GLOBAL__N_1L14RunCaptureItemEPv',
    'DrawStateLocked': '_ZN5renut3gpu15DrawStateLockedEPKh',
    'PushSharedConstants': '_ZN5renut3gpu12_GLOBAL__N_1L19PushSharedConstants',
    'PushFloatConstants': '_ZN5renut3gpu12_GLOBAL__N_1L18PushFloatConstantsEPN5plume',
    'Give': '_ZN5renut3gpu12_GLOBAL__N_111CapturePool4Give',
    'PagesCleanImpl': '_ZN5renut3gpu12_GLOBAL__N_1L14PagesCleanImpl',
    'PartClean': '_ZN5renut3gpu12_GLOBAL__N_1L9PartClean',
    'CardsProve': '_ZN5renut3gpu12_GLOBAL__N_1L10CardsProve',
    'BindWholeStreams': '_ZN5renut3gpu12_GLOBAL__N_1L16BindWholeStreams',
    'BindStreams': '_ZN5renut3gpu12_GLOBAL__N_1L11BindStreams',
    'PrepareGeometry': '_ZN5renut3gpu12_GLOBAL__N_1L15PrepareGeometry',
    'UploadVertexFetchData': '_ZN5renut3gpu12_GLOBAL__N_1L21UploadVertexFetchDataE',
    'UploadVertexFetchDataMemo': '_ZN5renut3gpu12_GLOBAL__N_1L25UploadVertexFetchDataMemo',
    'CheckedHash': '_ZN5renut3gpu12_GLOBAL__N_1L11CheckedHash',
    'RefreshBindingLocked': '_ZN5renut3gpu20RefreshBindingLocked',
    'RenderStateIdLocked': '_ZN5renut3gpu12_GLOBAL__N_1L19RenderStateIdLocked',
    'SpecInputsCompare': '_ZN5renut3gpu12_GLOBAL__N_1L17SpecInputsCompare',
    'SpecInputsSame': '_ZN5renut3gpu12_GLOBAL__N_1L14SpecInputsSame',
    'SsasrTexelStepWords': '_ZN5renut3gpu12_GLOBAL__N_1L19SsasrTexelStepWords',
    'RangeEntry': '_ZN5renut3gpu12_GLOBAL__N_1L10RangeEntry',
    'SwapWords': '_ZN5renut3gpu12_GLOBAL__N_1L9SwapWords',
    'GetStreamSource': '_ZN5renut3gpu12_GLOBAL__N_1L15GetStreamSource',
    'StreamSourceMemo': '_ZN5renut3gpu12_GLOBAL__N_1L16StreamSourceMemo',
    'SetSlotWords': '_ZN5renut3gpu12_GLOBAL__N_1L12SetSlotWords',
    'BindTargets': '_ZN5renut3gpu12_GLOBAL__N_1L11BindTargets',
    'FetchContainedOffset': '_ZN5renut3gpu12_GLOBAL__N_1L20FetchContainedOffset',
    'KeepTextureBytes': '_ZN5renut3gpu12_GLOBAL__N_1L16KeepTextureBytes',
    'ComputeViewport': '_ZN5renut3gpu12_GLOBAL__N_1L15ComputeViewport',
    'FindShaderLocked': '_ZN5renut3gpu16FindShaderLocked',
    'DescribeBoundFetches': '_ZN5renut3gpu12_GLOBAL__N_1L20DescribeBoundFetches',
    'records::Lookup': '_ZN5renut3gpu7records6Lookup',
    'CopyElementWords': '_ZN5renut3gpu12_GLOBAL__N_1L16CopyElementWords',
    'FetchCopyHeld': '_ZN5renut3gpu12_GLOBAL__N_1L13FetchCopyHeld',
    'DrawsWithoutPixelShader': '_ZN5renut3gpu23DrawsWithoutPixelShader',
    'BindTextureLocked': '_ZN5renut3gpu17BindTextureLocked',
    'Recorder::setVertexBuffers': '_ZN5banjo9renut_gpu6record12_GLOBAL__N_18Recorder16setVertexBuffers',
    'Recorder::Publish': '_ZN5banjo9renut_gpu6record12_GLOBAL__N_18Recorder7Publish',
    'render_thread::Run': '_ZN5renut3gpu13render_thread12_GLOBAL__N_1L3RunEv',
    'memcpy': 'memcpy', 'memset': 'memset', 'memcmp': 'memcmp',
    # (2026-12-10, layout 13) the per-draw functions e139's profile found outside the pinned block.
    'FastDrawLocked lambdas': '_ZZN5renut3gpu12_GLOBAL__N_1L14FastDrawLocked',
    'SetSampleMaskLocked lambdas': '_ZZN5renut3gpu12_GLOBAL__N_1L19SetSampleMaskLocked',
    'CheckBoundFetchEndians': '_ZN5renut3gpu12_GLOBAL__N_1L22CheckBoundFetchEndians',
    'UploadRing::Allocate': '_ZN5renut3gpu10UploadRing8Allocate',
    'StreamKey map': '_ZNKSt10_HashtableIN5renut3gpu12_GLOBAL__N_19StreamKey',
    'PendingExportSlotsMemo': '_ZN5renut3gpu12_GLOBAL__N_1L22PendingExportSlotsMemo',
    'ExpandElement<2>': '_ZN5renut3gpu12_GLOBAL__N_1L13ExpandElementILj2E',
}
_SMALL7 = ['RunRingDraws', 'RunCaptureItem', 'DrawStateLocked', 'PushSharedConstants', 'PushFloatConstants', 'Give',
           'PagesCleanImpl', 'PartClean', 'CardsProve', 'BindWholeStreams', 'BindStreams', 'PrepareGeometry',
           'UploadVertexFetchData', 'UploadVertexFetchDataMemo', 'CheckedHash', 'RefreshBindingLocked',
           'RenderStateIdLocked', 'SpecInputsCompare', 'SpecInputsSame', 'SsasrTexelStepWords', 'RangeEntry',
           'SwapWords', 'GetStreamSource', 'StreamSourceMemo', 'SetSlotWords', 'BindTargets', 'FetchContainedOffset',
           'KeepTextureBytes', 'ComputeViewport', 'FindShaderLocked', 'DescribeBoundFetches', 'records::Lookup',
           'CopyElementWords', 'FetchCopyHeld', 'DrawsWithoutPixelShader', 'BindTextureLocked',
           'Recorder::setVertexBuffers', 'Recorder::Publish', 'render_thread::Run', 'memcpy', 'memset', 'memcmp']
_BIG6 = ['FastDrawLocked', 'WholeGeometryTry', 'FillTextures', 'DeviceForDraw', 'PushFloatConstantsGroups',
         'DrawStateLockedInner']
# The layouts: units placed in this order, each at ALIGN(16 KB) + its phase; a unit is one function or a pack of
# them in that order (each at a 64-byte line). '7' is the first (commit 9d7cf9cd's script): six big ones and the
# rest in call order. '12' gives the four big functions of the rest phases of their own and splits the rest into the
# dense hot ones (call order) and the sparse ones.
LAYOUTS = {
    '7': [(n, [n]) for n in _BIG6] + [('the pack', _SMALL7)],
    '12': [(n, [n]) for n in _BIG6 + ['BindStreams', 'PrepareGeometry', 'UploadVertexFetchData', 'PushFloatConstants']] + [
        ('the dense pack', ['RunRingDraws', 'RunCaptureItem', 'DrawStateLocked', 'PushSharedConstants', 'Give',
                            'PagesCleanImpl', 'PartClean', 'CardsProve', 'BindWholeStreams', 'UploadVertexFetchDataMemo',
                            'CheckedHash', 'RefreshBindingLocked', 'RenderStateIdLocked', 'SpecInputsCompare',
                            'SpecInputsSame', 'SsasrTexelStepWords', 'RangeEntry', 'SwapWords', 'GetStreamSource',
                            'StreamSourceMemo', 'SetSlotWords', 'FetchContainedOffset', 'KeepTextureBytes',
                            'ComputeViewport', 'FindShaderLocked', 'DescribeBoundFetches', 'records::Lookup',
                            'FetchCopyHeld', 'Recorder::setVertexBuffers', 'Recorder::Publish', 'memcpy', 'memset',
                            'memcmp']),
        ('the sparse pack', ['BindTargets', 'CopyElementWords', 'DrawsWithoutPixelShader', 'BindTextureLocked',
                             'render_thread::Run']),
    ],
}
# '13' (2026-12-10): '12' and the per-draw functions still outside the block (~2 % of e139's render thread): the small
# ones in the dense pack, ExpandElement<2> (9 KB, a few hot lines) in the sparse one.
_L13_DENSE_MORE = ['FastDrawLocked lambdas', 'SetSampleMaskLocked lambdas', 'CheckBoundFetchEndians',
                   'PendingExportSlotsMemo', 'UploadRing::Allocate', 'StreamKey map']
LAYOUTS['13'] = LAYOUTS['12'][:-2] + [
    (LAYOUTS['12'][-2][0], LAYOUTS['12'][-2][1][:-3] + _L13_DENSE_MORE + LAYOUTS['12'][-2][1][-3:]),
    (LAYOUTS['12'][-1][0], LAYOUTS['12'][-1][1] + ['ExpandElement<2>']),
]
LIBC = {'memcpy': 'libc_a-memcpy.o', 'memset': 'libc_a-memset.o', 'memcmp': 'libc_a-memcmp.o'}

THREAD = re.compile(r'^-- thread \d+ "renut render": CPU ([\d.]+)%')
PC = re.compile(r'^\s+[\d.]+%\s+pc image\+0x([0-9a-f]+) x(\d+)')


def render_samples(paths, busy):
    """The render thread's pc samples from the profiler's reports where it was busier than 'busy' % (the race)."""
    pcs = collections.Counter()
    for path in paths:
        take = False
        for line in open(path, encoding='utf-8', errors='replace'):
            m = THREAD.match(line)
            if m:
                take = float(m.group(1)) >= busy
                continue
            if line.startswith('-- thread') or line.startswith('===='):
                take = False
                continue
            if take:
                m = PC.match(line)
                if m:
                    pcs[int(m.group(1), 16)] += int(m.group(2))
    return pcs


def functions(elf):
    out = subprocess.run([BIN + 'nm', '-S', elf], capture_output=True, text=True, check=True).stdout
    syms = []
    for l in out.split('\n'):
        f = l.split()
        if len(f) == 4 and f[2] in 'tTW':  # (W: a template's instance, as the StreamKey map's)
            syms.append((int(f[0], 16), int(f[1], 16), f[3]))
    return syms


def find_all(syms, pat):
    if pat in ('memcpy', 'memset', 'memcmp'):
        return [s for s in syms if s[2] == pat]
    return [s for s in syms if s[2].startswith(pat) and '_ZGV' not in s[2]]


def find(syms, pat):
    c = sorted(find_all(syms, pat), key=lambda s: -s[1])
    return c[0] if c else None


def span(syms, pat):
    # (2026-12-10) Every section the linker script's pattern takes lands in the member's slot (a prefix can match a
    # function's clones and a template's instances): their sizes, each to a line.
    return sum((s[1] + LINE - 1) // LINE * LINE for s in find_all(syms, pat))


def lines_of(pcs, sym):
    # The lines from the function's own start: pinned, every function starts at a line (a build that was not pinned
    # started them at 16 bytes, so its samples are placed as they will be).
    start, size, _ = sym
    c = collections.Counter()
    for a, n in pcs.items():
        if start <= a < start + size:
            c[(a - start) // LINE] += n
    return c, (size + LINE - 1) // LINE


def slot_bytes(size):
    # A pack member's room: its size and a quarter more (at least 512 bytes), to a line. The base (2026-12-10, port
    # 704) gives more than pgr4-nx's seventh (at least 256): every port syncs the base and adds code of its own, which
    # should not fail its link; a port that grows a member past its slot plans again.
    return (size + max(512, size // 4) + LINE - 1) // LINE * LINE


def cost(units, phases):
    sets = collections.defaultdict(list)
    for (_, c, _), ph in zip(units, phases):
        for k, v in c.items():
            sets[(ph // LINE + k) % SETS].append(v)
    t = 0
    for v in sets.values():
        if len(v) > WAYS:
            v.sort(reverse=True)
            t += sum(v[WAYS:])
    return t


def pattern(prefix):
    # Its own section in a plain build (and clones'), PGO's hot part, LTO's local copies: never PGO's cold part.
    return '*(.text.%s* .text.hot.%s*)' % (prefix, prefix)


def write_ld(layout, phases, offsets, ends, path):
    lines = [
        '\t\t/* pgr4-nx (2026-12-10, RENUT_PIN_HOT_CODE): the render thread\'s hot functions at fixed places in the',
        '\t\t   A57\'s L1 instruction cache (48 KB, three 16 KB ways, 64-byte lines), so that what the linker puts',
        '\t\t   elsewhere never moves them (docs/render-thread-emulation-plan.md, "The hot code pinned"). Each unit',
        '\t\t   (a function, or a pack of them at fixed offsets with room to grow) starts at ALIGN(16 KB) + its',
        '\t\t   phase. The',
        '\t\t   layout and phases: tools/switch/pin_plan.py. */',
    ]
    for u, ((label, members), ph) in enumerate(zip(layout, phases)):
        if len(members) == 1:
            lines.append('\t\t. = ALIGN(0x4000) + 0x%04x;  /* %s */' % (ph, label))
            m = members[0]
            lines.append('\t\t*libg.a:%s(.text .text.*)' % LIBC[m] if m in LIBC else '\t\t' + pattern(F[m]))
            continue
        # A pack: each member at its own offset from the pack's start, with room to grow (slot_bytes), so that a
        # member that changes leaves the others where they are; one that outgrows its room fails the link ('cannot
        # move location counter backwards'): plan again.
        start = '__renut_pin_pack%d' % u
        lines.append('\t\t%s = ALIGN(0x4000) + 0x%04x;  /* %s */' % (start, ph, label))
        for m in members:
            if m not in offsets[u]:
                continue
            lines.append('\t\t. = %s + 0x%x;' % (start, offsets[u][m]))
            lines.append('\t\t*libg.a:%s(.text .text.*)' % LIBC[m] if m in LIBC else '\t\t' + pattern(F[m]))
        lines.append('\t\t. = %s + 0x%x;' % (start, ends[u]))
    lines.append('\t\t. = ALIGN(64);')
    src = open(DEVKITPRO + '/libnx/switch.ld').read()
    anchor = '\t\tKEEP (*(.crt0))\n'
    if src.count(anchor) != 1:
        sys.exit('libnx switch.ld: no single crt0 line to place the block after')
    header = ('/* pgr4-nx (2026-12-10): libnx\'s switch.ld (devkitPro libnx) with the render thread\'s hot functions pinned\n'
              '   after crt0 (RENUT_PIN_HOT_CODE in app/CMakeLists.txt points the build\'s specs here). Written by\n'
              '   tools/switch/pin_plan.py --write; everything else is switch.ld as it was. */\n')
    open(path, 'w', newline='\n').write(header + src.replace(anchor, anchor + '\n'.join(lines) + '\n'))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--elf', action='append', required=True,
                    help='the build each --profile ran (one for all, or one each, in order): the same code')
    ap.add_argument('--profile', action='append', default=[],
                    help='rex_profile.log of a console run of --elf (none: with --phases --write, write without scoring)')
    ap.add_argument('--busy', type=float, default=50.0, help='reports with the render thread busier than this %%')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--restarts', type=int, default=40)
    ap.add_argument('--write', action='store_true')
    ap.add_argument('--target-elf', help='the build to be linked (its members\' sizes; default: the last --elf)')
    ap.add_argument('--layout', default='12', choices=sorted(LAYOUTS), help='the units (see LAYOUTS)')
    ap.add_argument('--phases', help='score these phases (comma-separated, the layout\'s units in order) '
                                     'instead of searching; with --write, write them')
    a = ap.parse_args()
    elfs = a.elf if len(a.elf) == len(a.profile) else [a.elf[0]] * len(a.profile)
    if a.profile and len(a.elf) not in (1, len(a.profile)):
        sys.exit('--elf: one, or one for each --profile')
    if not a.profile and not (a.phases and a.write):
        sys.exit('--profile: needed unless --phases and --write (write the given phases without scoring)')
    layout = LAYOUTS[a.layout]
    counts = [collections.Counter() for _ in layout]
    total = 0
    syms_cache = {}
    # The members' places from the build to be linked (--target-elf, else the last --elf): a pack's members at fixed
    # offsets with room to grow; a unit's size, to its end.
    target = functions(a.target_elf or elfs[-1])
    offsets = [{} for _ in layout]
    sizes = [0] * len(layout)
    for u, (label, members) in enumerate(layout):
        at = 0
        for m in members:
            t = find(target, F[m])
            if not t:
                if len(members) == 1:
                    sys.exit('not in the target build: %s' % m)
                continue
            offsets[u][m] = at
            at += t[1] if len(members) == 1 else slot_bytes(span(target, F[m]))
        sizes[u] = (at + LINE - 1) // LINE
    ends = [n * LINE for n in sizes]
    for elf, prof in zip(elfs, a.profile):
        pcs = render_samples([prof], a.busy)
        total += sum(pcs.values())
        syms = syms_cache.setdefault(elf, functions(elf))
        for u, (label, members) in enumerate(layout):
            for m in members:
                s = find(syms, F[m])
                if not s or m not in offsets[u]:
                    continue
                c, _ = lines_of(pcs, s)
                for k, v in c.items():
                    counts[u][offsets[u][m] // LINE + k] += v
    if not a.profile:
        # The base (2026-12-10, port 704): the given phases written with the target build's sizes, nothing scored.
        given = [int(x, 0) for x in a.phases.split(',')]
        if len(given) != len(layout) or any(p % LINE for p in given):
            sys.exit('--phases: %d phases, each a multiple of %d' % (len(layout), LINE))
        for (label, members), u in zip(layout, range(len(layout))):
            print('  %-26s %7d bytes, %d of %d members in the target build' % (
                label, ends[u], len(offsets[u]), len(members)))
        write_ld(layout, given, offsets, ends, os.path.join(HERE, 'renut_switch.ld'))
        print('wrote', os.path.join(HERE, 'renut_switch.ld'))
        return
    if not total:
        sys.exit('no render-thread samples (wrong --profile, or --busy too high)')
    units = [(label, counts[u], sizes[u]) for u, (label, _) in enumerate(layout)]
    placed = sum(sum(u[1].values()) for u in units)
    print('%d render-thread samples, %.1f %% in the placed code' % (total, 100.0 * placed / total))
    for label, c, n in units:
        print('  %-26s %7d bytes, %4d sampled lines, %5.1f %% of the samples' % (
            label, n * LINE, len(c), 100.0 * sum(c.values()) / total))
    if a.phases:
        given = [int(x, 0) for x in a.phases.split(',')]
        if len(given) != len(units) or any(p % LINE for p in given):
            sys.exit('--phases: %d phases, each a multiple of %d' % (len(units), LINE))
        print('cost of the phases given: %d' % cost(units, given))
        if a.write:
            write_ld(layout, given, offsets, ends, os.path.join(HERE, 'renut_switch.ld'))
            print('wrote', os.path.join(HERE, 'renut_switch.ld'))
        return
    rnd = random.Random(a.seed)
    best, best_ph = None, None
    for _ in range(a.restarts):
        ph = [rnd.randrange(SETS) * LINE for _ in units]
        c = cost(units, ph)
        improved = True
        while improved:
            improved = False
            for i in range(len(units)):
                for cand in rnd.sample(range(SETS), 64):
                    old, ph[i] = ph[i], cand * LINE
                    c2 = cost(units, ph)
                    if c2 < c:
                        c, improved = c2, True
                    else:
                        ph[i] = old
        if best is None or c < best:
            best, best_ph = c, list(ph)
    print('cost (samples in lines past three a set): %d' % best)
    for (label, _, _), ph in zip(units, best_ph):
        print('  %-26s phase 0x%04x' % (label, ph))
    if a.write:
        path = os.path.join(HERE, 'renut_switch.ld')
        write_ld(layout, best_ph, offsets, ends, path)
        print('wrote', path)


if __name__ == '__main__':
    main()
