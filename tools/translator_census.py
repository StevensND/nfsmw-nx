#!/usr/bin/env python3
"""Which of a game's shaders two of the translator's fixes change (ports 1201 and 1202, 2026-12-26, from fh1-nx).

    python tools/translator_census.py --shaders <the game's shader containers> [--exe <XenosRecomp>] [--list]

Runs the built translator over the containers without compiling anything (BANJO_HLSL_DUMP_ONLY: seconds) and counts its
census lines: vertex shaders with a mini fetch whose index was replaced since its full fetch (port 1201), and pixel shaders
whose cube ops can pass the array's 16 places (port 1202). Those shaders have a new text, so new variants: their DKSHs are
made again (the shader package and the DKSH cache). Every other shader's text is byte for byte the same.
Exit code 0 whatever it finds; 2 when the translator cannot be run.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KINDS = (('vfetch index latched', 'port 1201, a mini vertex fetch after its index was replaced'),
         ('cube directions wrapped', 'port 1202, more cube ops than the array has places'))


def count(log):
    """{kind: sorted shader names} of the translator's log."""
    return {kind: sorted(set(re.findall(r'^%s ([vp]s_[0-9A-F]{16})\b' % re.escape(kind), log, re.M))) for kind, _ in KINDS}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--shaders', required=True)
    ap.add_argument('--exe', default=os.path.join(ROOT, 'app', 'out', 'pc', 'xenos_recomp', 'build', 'XenosRecomp', 'XenosRecomp.exe'))
    ap.add_argument('--common', default=os.path.join(ROOT, 'app', 'thirdparty', 'reblue-XenosRecomp', 'XenosRecomp', 'shader_common.h'))
    ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    if not os.path.isfile(a.exe) or not os.path.isdir(a.shaders):
        print('translator_census: no translator at %s, or no folder %s' % (a.exe, a.shaders))
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, BANJO_HLSL_DUMP_ONLY='1')
        env.pop('BANJO_DEKO3D_SPIRV_DIR', None)
        r = subprocess.run([a.exe, a.shaders, os.path.join(tmp, 'cache.bin'), a.common, tmp], env=env, capture_output=True,
                           text=True, errors='replace')
    if r.returncode:
        print('translator_census: the translator ended with %d\n%s' % (r.returncode, (r.stderr or r.stdout)[-800:]))
        return 2
    for (kind, what), names in zip(KINDS, count(r.stderr + '\n' + r.stdout).values()):
        print('%s: %d shaders' % (what, len(names)))
        if a.list:
            for n in names:
                print('  ' + n)
    return 0


if __name__ == '__main__':
    sys.exit(main())
