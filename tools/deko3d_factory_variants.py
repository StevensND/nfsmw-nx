#!/usr/bin/env python3
"""Port 1135 (Enslaved-NX's tools/deko3d_ue3_variants.py, 2026-12-26): the specialised shader variants a game with fixed vertex
factories (Unreal Engine 3) asks for the first time it draws a shader nobody has recorded.

tools/deko3d_variant_predict.py guesses whole pipelines from the drawn ones nearest to a shader. What Enslaved's console still
compiled in a chapter without a recording (230 variants) was simpler:
  - vertex shaders: their packed vertex layout (constants 1430 up), alone or with the outputs the pixel shader reads (905).
    The engine's vertex factories fix the layout: shaders that read the same attribute locations share it (26 location sets
    there, 1 to 3 layouts each), so a shader never drawn takes its set's layouts, or, when no listed shader has its set, those of
    the layouts that feed all it reads (tools/deko3d_variant_cache.py layout_specs);
  - pixel shaders: the output mask alone (901), with and without the early depth test (909).
Those are written here for every shader, in the form of the console's own log, so one tool still does the compiling:

  python tools/deko3d_factory_variants.py --list pipeline_list.bin [--list ...] --out factory_variants.log
  python tools/deko3d_variant_cache.py ... --runtime-log factory_variants.log --runtime-log <the console's logs>

--check LOG: how many of the variants a console's log names are in the set (what to try first: is the game of this kind?).
--masks bounds the size: Enslaved's set was 302,894 variants, 605 MB of DKSH (compress it: --dksh-dict). A draw never stops for
one of these (ports 1132-1134: it draws with a stand-in meanwhile); they save the slower frames and the console's compiles.
Lists and logs hold no game data but hashes.
"""
import argparse
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import deko3d_variant_cache as cache  # noqa: E402

ZERO = '0' * 16
RV_RE = re.compile(r'const uint g_rv(\d+) = ')
LOG_RE = re.compile(r'run-time variant \(stage (\d+), \d+ bytes, base (\d+) bytes ([0-9a-f]{16})\): ([\d u;]*)')
EXTRA = (929, 932, 1403)  # what a vertex shader's variants hold beside 905 and the layout


def factory_variants(text, lists, glsl_dir, masks, layouts_only):
    """{shader: {((constant, value), ...)}} for every shader of text {'vs_<HASH>' or 'ps_<HASH>': its GLSL}, and a line of
    figures"""
    ids = {n: {int(i) for i, _ in cache.DEFINE_RE.findall(t)} for n, t in text.items()}
    place = {n: tuple(sorted(int(x) for x in RV_RE.findall(t))) for n, t in text.items() if n.startswith('vs_')}
    # the layouts of each set of attribute locations, the most common first ((1470 up, the attributes themselves, are the
    # pipeline's: no shader text has them)
    by_place, records = collections.defaultdict(collections.Counter), {}
    for path in lists:
        for vs, layouts in cache.read_raw_inputs(path, glsl_dir).items():
            if 'vs_' + vs not in place:
                continue
            for layout in layouts:
                by_place[place['vs_' + vs]][tuple(sorted((k, v) for k, v in layout.items() if k < 1470))] += 1
        records.update(dict.fromkeys(cache.read_layouts(path)))
    formats = cache.render_formats()
    rest, masks901 = collections.Counter(), collections.Counter()
    for path in lists:
        for (vs, ps), spec in cache.read_list(path, False, primary_only=True):
            if 'vs_' + vs in ids:
                rest[tuple((k, spec[k]) for k in EXTRA if k in spec and k in ids['vs_' + vs])] += 1
            if ps != ZERO and spec.get(901):
                masks901[spec[901]] += 1
    rest = [r for r, _ in rest.most_common(4)] or [()]
    masks901 = [m for m, _ in masks901.most_common(2)]
    inputs = collections.Counter(cache.location_mask(t, cache.LOC_IN_RE) for n, t in text.items() if n.startswith('ps_'))

    wanted, inferred, unknown = {}, 0, 0
    for name, has in ids.items():
        sets = wanted[name] = set()
        if name.startswith('ps_'):
            if 901 in has and not layouts_only:
                for m in masks901:
                    sets.add(((901, m),))
                    if 909 in has:
                        sets.add(((901, m), (909, 1)))
            continue
        layouts = list(by_place.get(place[name], ()))
        if place[name] and not layouts:
            layouts = [tuple(sorted(s.items())) for s in
                       cache.layout_specs(text[name], cache.spec_defaults(text[name]), records, formats)]
            inferred += bool(layouts)
            unknown += not layouts
        outs = cache.location_mask(text[name], cache.LOC_OUT_RE)
        read = collections.Counter({0: 1})  # (no pixel shader: a depth-only draw)
        for mask, n in inputs.items():
            read[mask & outs] += n
        for layout in layouts or [()]:
            sets.add(layout)
            if layouts_only:
                continue
            for mask, _ in read.most_common(masks):
                for r in rest:
                    spec = {**dict(r), **dict(layout)}
                    if 905 in has and mask != outs:
                        spec[905] = mask
                    sets.add(tuple(sorted((k, v) for k, v in spec.items() if k in has)))
        sets.discard(())
    count = {p: sum(len(s) for n, s in wanted.items() if n.startswith(p)) for p in ('vs_', 'ps_')}
    figures = (f'{len(ids)} shaders; {len(by_place)} sets of vertex inputs in the lists; {inferred} vertex shaders with '
               f'another set given the layouts that feed it, {unknown} without any; {count["vs_"]} vertex and '
               f'{count["ps_"]} pixel variants; the vertex shaders\' other constants {rest}, output masks {masks901}')
    return wanted, figures


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--list', action='append', required=True)
    ap.add_argument('--glsl', default=os.path.join(cache.ROOT, 'out', 'deko3d_shaders', 'glsl_opt'))
    ap.add_argument('--masks', type=int, default=12, help='the output sets (905) a vertex shader gets, most common first')
    ap.add_argument('--layouts-only', action='store_true',
                    help='only the vertex layouts alone, a small set (tools/deko3d_variant_cache.py --layout-cross makes the '
                         "same and more, in the renderer's stand-in form)")
    ap.add_argument('--check', action='append', default=[], metavar='LOG')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()

    text = {}
    for name in sorted(os.listdir(a.glsl)):
        if re.fullmatch(r'(vs|ps)_[0-9A-F]{16}\.glsl', name):  # the bytes as they are: the console hashes them so
            text[name[:-5]] = open(os.path.join(a.glsl, name), 'rb').read().decode('utf-8')
    if not text:
        sys.exit(f'deko3d_factory_variants: no vs_ / ps_ GLSL files in {a.glsl}')
    wanted, figures = factory_variants(text, a.list, a.glsl, a.masks, a.layouts_only)
    print('deko3d_factory_variants: ' + figures)

    base = {n: cache.fnv1a64(t.encode('utf-8')) for n, t in text.items()}
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        for name, sets in wanted.items():
            size = len(text[name].encode('utf-8'))
            for s in sorted(sets):
                f.write(f'uam: predicted run-time variant (stage {0 if name.startswith("vs_") else 4}, 0 bytes, base {size} '
                        f'bytes {base[name]:016x}): ' + ''.join(f'{k} {v}u;' for k, v in s) + '\n')
    of = collections.defaultdict(list)
    for n, h in base.items():
        of[h].append(n)
    for path in a.check:
        have, lack = 0, collections.Counter()
        for m in LOG_RE.finditer(open(path, encoding='utf-8', errors='replace').read()):
            s = tuple((int(x.split()[0]), int(x.split()[1][:-1])) for x in m[4].split(';') if x.strip())
            names = of.get(int(m[3], 16), ())
            if any(s in wanted[n] for n in names):
                have += 1
            else:
                lack[(m[1], ' '.join(str(k) for k, _ in s if k < 1430) if names else 'another shader package')] += 1
        print(f'{path}: {have} of {have + sum(lack.values())} in the set; not: {lack.most_common(12)}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
