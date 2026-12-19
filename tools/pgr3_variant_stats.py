#!/usr/bin/env python3
"""pgr3-nx (2026-12-02): the console's own shader variants (banjo_deko3d_variant_log's deko3d_variants.txt) compiled by
the PC build of uam, per shader weighted by the console's GPU profile (renut_gpu_profile with
banjo_renut_diag_gpu_shaders): what a change to the translator or to tools/deko3d_glsl_opt.py does to the code the
console runs. tools/deko3d_shader_stats.py does the same from pipeline lists, whose keys lack the constants the
renderer adds at run time (the bools, the alpha function, the fetch conversions), so its variants are larger than the
console's. Keep only the specialised lines of the log (`grep " 903=" deko3d_variants.txt`): the others are the generic
prebuild variants, drawn only while the specialised one compiles.

    python tools/pgr3_variant_stats.py --variants deko3d_variants.txt --gpu-log renut_NNN.log [--gpu-log ...]
        [--glsl out/deko3d_shaders/glsl_opt] [--base-glsl DIR] [--top 20] [--dump DIR] [--stage ps|vs]

Per shader: its GPU ms (all the logs' profiles summed; a vertex shader gets each pixel shader's ms shared out over the
pipelines that draw it), its variants' mean instructions and GPRs, the mean of each class; with --base-glsl the same
for another tree and the change, and the GPU-weighted change of the whole set.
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

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NONE = '0000000000000000'


def read_variants(path):
    pipelines = []
    for line in open(path, encoding='utf-8', errors='replace'):
        parts = line.split()
        if len(parts) < 4 or parts[0] != 'vs' or parts[2] != 'ps':
            continue
        spec = {}
        for p in parts[4:]:
            k, _, v = p.partition('=')
            if k.isdigit() and v.isdigit():
                spec[int(k)] = int(v) & 0xFFFFFFFF
        spec[dvc.FLAG_TESS] = 1
        if 'depth' in parts:
            at = parts.index('depth')
            try:
                spec[dvc.FLAG_DEPTH_WRITES] = dvc.depth_writes(int(parts[at + 1], 16))
            except (ValueError, IndexError):
                pass
        if 'gs' in parts:
            at = parts.index('gs')
            if at + 1 < len(parts) and parts[at + 1].isdigit():
                spec[dvc.FLAG_GS] = int(parts[at + 1])
        pipelines.append(((parts[1], parts[3]), spec))
    return pipelines


def variants_of(glsl, pipelines, only=None, stage='ps'):
    cache = {}

    def shader(prefix, h):
        name = f'{prefix}_{h}.glsl'
        if name not in cache:
            p = os.path.join(glsl, name)
            text = open(p, 'rb').read().decode('utf-8') if os.path.isfile(p) else None
            cache[name] = (text, dvc.spec_defaults(text)) if text is not None else None
        return cache[name]

    out = collections.defaultdict(dict)
    for (vh, ph), spec in pipelines:
        key = ph if stage == 'ps' else vh
        if key == NONE or (only and key not in only):
            continue
        vs = shader('vs', vh)
        ps = None if ph == NONE else shader('ps', ph)
        me = ps if stage == 'ps' else vs
        if me is None:
            continue
        sspec = dvc.stage_spec(stage, spec, vs[0] if vs else None, ps[0] if ps else None, ps is not None)
        defines = dvc.variant_defines(me[1], sspec)
        text = dvc.variant_text(me[0], defines).encode('utf-8')
        out[key][dvc.fnv1a64(text)] = text
    return out


def compile_one(text, stage):
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = os.path.join(tmp, 'v.glsl'), os.path.join(tmp, 'v.dksh')
        open(src, 'wb').write(text)
        r = subprocess.run([st.UAM, '-s', stage, '-o', dst, src], capture_output=True, text=True)
        if r.returncode or not os.path.isfile(dst):
            return None
        return st.dksh_stats(open(dst, 'rb').read())


def measure(variants, jobs, stage):
    st.TABLE = st.opcode_table()
    flat = [(h, k, t) for h, d in variants.items() for k, t in d.items()]
    res = collections.defaultdict(list)
    with cf.ThreadPoolExecutor(jobs) as ex:
        for (h, k, t), s in zip(flat, ex.map(lambda x: compile_one(x[2], stage), flat)):
            if s:
                res[h].append(s)
    summary = {}
    for h, ss in res.items():
        n = len(ss)
        cls = collections.Counter()
        for s in ss:
            cls.update(s['classes'])
        summary[h] = {'n': n, 'instr': sum(s['instr'] for s in ss) / n, 'gprs': sum(s['gprs'] for s in ss) / n,
                      'classes': {c: v / n for c, v in cls.items()}}
    return summary


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--variants', action='append', required=True)
    ap.add_argument('--gpu-log', action='append', default=[])
    ap.add_argument('--glsl', default=os.path.join(ROOT, 'out', 'deko3d_shaders', 'glsl_opt'))
    ap.add_argument('--base-glsl')
    ap.add_argument('--top', type=int, default=20)
    ap.add_argument('--jobs', type=int, default=8)
    ap.add_argument('--dump', help="write each top shader's first variant text there")
    ap.add_argument('--stage', choices=('ps', 'vs'), default='ps')
    a = ap.parse_args()
    pipelines = []
    for v in a.variants:
        pipelines += read_variants(v)
    ms = dict(st.gpu_weights(a.gpu_log)[0]) if a.gpu_log else {}
    if a.stage == 'vs' and ms:  # a pixel shader's ms shared out over the vertex shaders of its pipelines
        uses = collections.Counter(ph for (vh, ph), _ in pipelines)
        vms = collections.Counter()
        for (vh, ph), _ in pipelines:
            if uses[ph]:
                vms[vh] += ms.get(ph, 0.0) / uses[ph]
        ms = dict(vms)
    ustage = 'frag' if a.stage == 'ps' else 'vert'
    top = [h for h, _ in sorted(ms.items(), key=lambda kv: -kv[1])][:a.top] if ms else None
    only = set(top) if top else None
    cur = measure(variants_of(a.glsl, pipelines, only, a.stage), a.jobs, ustage)
    base = measure(variants_of(a.base_glsl, pipelines, only, a.stage), a.jobs, ustage) if a.base_glsl else None
    total_ms = sum(ms.values()) or 1.0
    wsum = wbase = 0.0
    for h in (top or sorted(cur)):
        c = cur.get(h)
        if not c:
            continue
        w = ms.get(h, 0.0)
        line = f'{a.stage}_{h}  {w:7.1f} ms  {c["n"]:3d} var  instr {c["instr"]:7.1f}  gprs {c["gprs"]:5.1f}  ' + \
               ' '.join(f'{k} {v:.0f}' for k, v in sorted(c['classes'].items(), key=lambda kv: -kv[1]))
        if base and h in base:
            b = base[h]
            line += f'   | base {b["instr"]:7.1f} ({(c["instr"] - b["instr"]) / b["instr"] * 100:+.1f} %)'
            wsum += w * c['instr']
            wbase += w * b['instr']
        print(line)
        if a.dump:
            os.makedirs(a.dump, exist_ok=True)
            text = next(iter(variants_of(a.glsl, pipelines, {h}, a.stage)[h].values()))
            open(os.path.join(a.dump, f'{a.stage}_{h}.glsl'), 'wb').write(text)
    if base and wbase:
        print(f'GPU-time weighted instructions: {wsum / total_ms:.1f} against {wbase / total_ms:.1f} '
              f'({(wsum - wbase) / wbase * 100:+.2f} %)')


if __name__ == '__main__':
    main()
