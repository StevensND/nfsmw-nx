#!/usr/bin/env python3
"""Port 537 (from pgr3-nx's tools/pgr3_shader_equiv.py, 2026-12-03): two trees of game GLSL (tools/deko3d_glsl_opt.py's output before and after a change) compared
on the console's own shader variants (banjo_deko3d_variant_log's deko3d_variants.txt, the specialised lines): each
variant's text from both trees compiled by the PC uam and run by tools/nvir_equiv.py on random inputs (exact: every
written pixel's bits the same), with the instructions and GPRs of each, weighted by the GPU profile's ms (renut_gpu_profile
with banjo_renut_diag_gpu_shaders) when logs are given. Reads only.

    python tools/shader_equiv.py --variants V.txt --old DIR --new DIR [--gpu-log renut_NNN.log ...]
        [--stage ps|vs] [--top N] [--lanes 4096] [--jobs 10] [--only HASH,...]
    python tools/shader_equiv.py --list pipeline_list.bin --old DIR --new DIR [--drop 1350-1355,1404] ...
Exit status 1 when any variant differs (or fails to compile on one side only).

vivapinata-nx's notes (2026-12-04): --list reads a Renut pipeline list (renut_pipeline_list's pipeline_list.bin,
tools/deko3d_variant_cache.py read_list: each record's own pipeline, none of its A/B halves) for a port that has no
banjo_deko3d_variant_log; --drop takes constants out first, as deko3d_variant_cache.py's --drop. A vertex variant that
carries the bound-fetch words (constants 1361-1376: pass vfetch, and vfetchbound's older-XDK form g_UboShared.v[66+k])
is checked without them: tools/nvir_equiv.py fills the constant buffer with random words, which never equal the words
the key holds (BoundSpecWords made them from the same buffer), so such a variant always came out "differ" (two of
Viva Pinata's shaders; with 1361-1376 unset, all their variants were the same bits). --keep-bound checks them as they
are.
"""
import argparse
import collections
import concurrent.futures as cf
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import deko3d_shader_stats as st  # noqa: E402
import deko3d_variant_cache as dvc  # noqa: E402
import nvir_equiv as ne  # noqa: E402
import pgr3_variant_stats as pvs  # noqa: E402

NONE = pvs.NONE


BOUND_SPEC = range(1361, 1377)  # the bound-fetch words (render/draw.cpp BoundSpecWords; passes vfetch, vfetchbound)
BOUND_DROPPED = [0]


def pairs_of(old, new, pipelines, only, stage, keep_bound=False):
    cache = {}

    def shader(root, prefix, h):
        name = (root, f'{prefix}_{h}.glsl')
        if name not in cache:
            p = os.path.join(root, name[1])
            text = open(p, 'rb').read().decode('utf-8') if os.path.isfile(p) else None
            cache[name] = (text, dvc.spec_defaults(text)) if text is not None else None
        return cache[name]

    out = collections.defaultdict(dict)
    for (vh, ph), spec in pipelines:
        key = ph if stage == 'ps' else vh
        if key == NONE or (only and key not in only):
            continue
        if stage == 'vs' and not keep_bound and any(k in spec for k in BOUND_SPEC):
            # The checker's random constant buffer never holds the words these constants say it holds: checked
            # without them (the module docstring).
            spec = {k: v for k, v in spec.items() if k not in BOUND_SPEC}
            BOUND_DROPPED[0] += 1
        texts = []
        for root in (old, new):
            vs = shader(root, 'vs', vh)
            ps = None if ph == NONE else shader(root, 'ps', ph)
            me = ps if stage == 'ps' else vs
            if me is None:
                texts = None
                break
            sspec = dvc.stage_spec(stage, spec, vs[0] if vs else None, ps[0] if ps else None, ps is not None)
            texts.append(dvc.variant_text(me[0], dvc.variant_defines(me[1], sspec)))
        if texts:
            out[key][dvc.fnv1a64(texts[0].encode('utf-8'))] = tuple(texts)
    return out


def stats_of(text, stage, flags=None):
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = os.path.join(tmp, 'v.glsl'), os.path.join(tmp, 'v.dksh')
        open(src, 'w', encoding='utf-8', newline='\n').write(text)
        env = dict(os.environ, UAM_BANJO_FLAGS=str(flags)) if flags is not None else None
        r = subprocess.run([st.UAM, '-s', stage, '-o', dst, src], capture_output=True, text=True, env=env)
        if r.returncode or not os.path.isfile(dst):
            return None
        return st.dksh_stats(open(dst, 'rb').read())


def pre_program(text):
    """The banjo-dk line's pre= (pass preshader's program, made by the CPU each draw into registers 257-271) and
    whether this variant reads it (constant 1406 set)."""
    import re
    m = re.search(r'^// banjo-dk .*?\bpre=(\S*)', text, re.M)
    on = re.search(r'^#define SPIRV_CROSS_CONSTANT_ID_1406 ([1-9]\d*)u', text, re.M) is not None
    return (m.group(1) if m else ''), on


def check_pair(item):
    h, ta, tb, stage, lanes, fa, fb = item
    st.TABLE = st.TABLE or st.opcode_table()
    sa, sb = stats_of(ta, stage, fa), stats_of(tb, stage, fb)
    if sa is None or sb is None:
        return h, None, sa, sb, 'uam failed on ' + ('the old' if sa is None else 'the new')
    (pa, on_a), (pb, on_b) = pre_program(ta), pre_program(tb)
    if (on_a or on_b) and pa != pb:
        # The registers the CPU fills differ: the simulation's random registers would not be the same values.
        return h, None, sa, sb, 'not checked: the preshader program changed (pre= differs with constant 1406 on)'
    try:
        same, detail = ne.compare_texts(ta, tb, stage, lanes, fa, fb)
    except Exception as e:  # noqa: BLE001
        same, detail = None, f'not checked: {e}'
    return h, same, sa, sb, detail


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--variants', action='append', default=[], help="banjo_deko3d_variant_log's deko3d_variants.txt")
    ap.add_argument('--list', action='append', default=[], help='a Renut pipeline list (pipeline_list.bin)')
    ap.add_argument('--drop', help="constant ids taken out of every pipeline first ('1350-1355,1404')")
    ap.add_argument('--keep-bound', action='store_true',
                    help='vertex variants checked with their bound-fetch constants 1361-1376 (false differences)')
    ap.add_argument('--old', required=True)
    ap.add_argument('--new', required=True)
    ap.add_argument('--gpu-log', action='append', default=[])
    ap.add_argument('--stage', choices=('ps', 'vs'), default='ps')
    ap.add_argument('--top', type=int, default=0)
    ap.add_argument('--only')
    ap.add_argument('--lanes', type=int, default=4096)
    ap.add_argument('--jobs', type=int, default=10)
    ap.add_argument('--quiet', action='store_true')
    ap.add_argument('--old-flags', type=int, help="UAM_BANJO_FLAGS for the old side (uam's default: 1471)")
    ap.add_argument('--new-flags', type=int, help='UAM_BANJO_FLAGS for the new side')
    ap.add_argument('--generic', action='store_true', help="also every shader's generic text (default constants)")
    ap.add_argument('--bad-list', help='write the hashes of the shaders with a variant not the same, one a line')
    a = ap.parse_args()
    import numpy as np
    np.seterr(all='ignore')
    st.TABLE = st.opcode_table()
    pipelines = []
    for v in a.variants:
        pipelines += pvs.read_variants(v)
    for path in a.list:
        pipelines += dvc.read_list(path, False, primary_only=True)
    if not pipelines:
        sys.exit('shader_equiv: no pipelines (give --variants or --list)')
    if a.drop:
        ids = set()
        for part in a.drop.split(','):
            lo, _, hi = part.partition('-')
            ids.update(range(int(lo), int(hi or lo) + 1))
        pipelines = [(h, {k: v for k, v in sp.items() if k not in ids}) for h, sp in pipelines]
    ms = dict(st.gpu_weights(a.gpu_log)[0]) if a.gpu_log else {}
    if a.stage == 'vs' and ms:
        uses = collections.Counter(ph for (vh, ph), _ in pipelines)
        vms = collections.Counter()
        for (vh, ph), _ in pipelines:
            if uses[ph]:
                vms[vh] += ms.get(ph, 0.0) / uses[ph]
        ms = dict(vms)
    only = set(a.only.split(',')) if a.only else None
    if a.top and ms:
        only = set(h for h, _ in sorted(ms.items(), key=lambda kv: -kv[1])[:a.top]) | (only or set())
    pairs = pairs_of(a.old, a.new, pipelines, only, a.stage, a.keep_bound)
    if BOUND_DROPPED[0]:
        print(f'{BOUND_DROPPED[0]} vertex variants checked without their bound-fetch constants 1361-1376 '
              f'(--keep-bound: with them)')
    if a.generic:
        # Every shader's generic text too (its constants' defaults): the shaders no console variant has drawn yet.
        prefix = a.stage + '_'
        for n in sorted(os.listdir(a.new)):
            if not (n.startswith(prefix) and n.endswith('.glsl')):
                continue
            h = n[3:19]
            if only and h not in only:
                continue
            po, pn = os.path.join(a.old, n), os.path.join(a.new, n)
            if os.path.isfile(po):
                ta, tb = open(po, encoding='utf-8').read(), open(pn, encoding='utf-8').read()
                pairs.setdefault(h, {})['generic'] = (ta, tb)
    ustage = 'frag' if a.stage == 'ps' else 'vert'
    diff_flags = a.old_flags != a.new_flags
    items = [(h, ta, tb, ustage, a.lanes, a.old_flags, a.new_flags) for h, d in pairs.items() for ta, tb in d.values()
             if ta != tb or diff_flags]
    unchanged = sum(1 for d in pairs.values() for ta, tb in d.values() if ta == tb and not diff_flags)
    per = collections.defaultdict(lambda: {'n': 0, 'ia': 0.0, 'ib': 0.0, 'ga': 0.0, 'gb': 0.0, 'bad': 0, 'unk': 0})
    bad = []
    with cf.ProcessPoolExecutor(a.jobs) as ex:
        for h, same, sa, sb, detail in ex.map(check_pair, items, chunksize=2):
            p = per[h]
            if same is False or sa is None or sb is None:
                p['bad'] += 1
                bad.append((h, detail))
                continue
            if same is None:
                p['unk'] += 1
                bad.append((h, detail))
            p['n'] += 1
            p['ia'] += sa['instr']
            p['ib'] += sb['instr']
            p['ga'] += sa['gprs']
            p['gb'] += sb['gprs']
    total_ms = sum(ms.get(h, 0.0) for h in pairs) or 1.0
    wa = wb = 0.0
    rows = []
    for h, p in per.items():
        if not p['n']:
            continue
        ia, ib = p['ia'] / p['n'], p['ib'] / p['n']
        w = ms.get(h, 0.0)
        wa += w * ia
        wb += w * ib
        rows.append((w, h, p, ia, ib))
    rows.sort(key=lambda r: (-r[0], r[1]))
    if not a.quiet:
        for w, h, p, ia, ib in rows[:40]:
            flag = '' if not (p['bad'] or p['unk']) else f"  !! {p['bad']} differ, {p['unk']} unchecked"
            print(f"{a.stage}_{h} {w:7.1f} ms {p['n']:3d} var  instr {ia:6.1f} -> {ib:6.1f} ({(ib - ia) / ia * 100:+5.1f} %)"
                  f"  gprs {p['ga'] / p['n']:4.1f} -> {p['gb'] / p['n']:4.1f}{flag}")
    checked = sum(p['n'] for p in per.values())
    print(f'{len(items)} changed variants ({unchanged} unchanged texts) of {len(pairs)} shaders: {checked} checked, '
          f'{len(bad)} not the same or not checked')
    for h, d in bad[:12]:
        print(f'  {a.stage}_{h}: {d}')
    if a.bad_list:
        with open(a.bad_list, 'w', encoding='utf-8', newline='\n') as f:
            for h in sorted(set(h for h, d in bad if not d.startswith('not checked'))):
                f.write(h + '\n')
    unchanged_w = sum(ms.get(h, 0.0) for h in pairs if h not in per)
    if ms and wa:
        print(f'GPU-time weighted instructions of the changed shaders: {wb / total_ms:.2f} against {wa / total_ms:.2f} '
              f'a profiled ms ({(wb - wa) / wa * 100:+.2f} % of theirs; {unchanged_w:.0f} of {total_ms:.0f} ms in '
              f'shaders without a change)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
