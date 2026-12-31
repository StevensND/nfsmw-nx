#!/usr/bin/env python3
"""Port 1136: builds tools/dmc_ue3_shader_scan.cpp with libmspack's LZX decoder and a second one for XMemCompress's streams
(no pad byte after a stored block of odd size), made here from the same lzxd.c, which stays as it is for the XEX loader.

  python tools/build_dmc_ue3_shader_scan.py [out.exe]      (default: out/tools/dmc_ue3_shader_scan.exe)
CLANG_BIN names another folder with clang and clang++ than devkitPro's MSYS2 clang64.
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MSPACK = os.path.join(ROOT, 'sdk', 'thirdparty', 'libmspack', 'libmspack', 'mspack')
EXE = '.exe' if os.name == 'nt' else ''


def xmem_decoder(text):
    """lzxd.c without the pad byte, its functions named lzxd_xmem_..."""
    text, n = re.subn(r'\(lzx->block_length & 1\)\)', '0)', text)
    if n != 1:
        raise SystemExit(f'build_dmc_ue3_shader_scan: lzxd.c has the pad byte\'s test {n} times, not once: look at it')
    return re.sub(r'\blzxd_(?=(init|set_reference_data|set_output_length|decompress|free)\b)', 'lzxd_xmem_', text)


def clang(name):
    folder = os.environ.get('CLANG_BIN', 'C:/devkitPro/msys2/clang64/bin' if os.name == 'nt' else '')
    return os.path.join(folder, name + EXE) if folder else name


def build(out, source=None, flags=()):
    """The scanner, or another source that includes it (tools/tests/ue3_scan_lzx_pad_test.py)."""
    source = source or os.path.join(ROOT, 'tools', 'dmc_ue3_shader_scan.cpp')
    env = dict(os.environ)
    env['PATH'] = os.path.dirname(clang('clang')) + os.pathsep + env.get('PATH', '')
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='ue3_scan_') as tmp:
        lzxd = open(os.path.join(MSPACK, 'lzxd.c'), encoding='latin-1', newline='').read()
        copy = os.path.join(tmp, 'lzxd_xmem.c')
        open(copy, 'w', encoding='latin-1', newline='').write(xmem_decoder(lzxd))
        objects = []
        for c in (os.path.join(MSPACK, 'lzxd.c'), os.path.join(MSPACK, 'system.c'), copy):
            objects.append(os.path.join(tmp, os.path.basename(c)[:-2] + '.o'))
            subprocess.run([clang('clang'), '-O2', '-w', '-c', '-I', MSPACK, c, '-o', objects[-1]], check=True, env=env)
        subprocess.run([clang('clang++'), '-O2', '-std=c++20', '-static', '-DXXH_INLINE_ALL', '-DUE3_SCAN_XMEM_LZX=1', *flags,
                        '-I', MSPACK, '-I', os.path.join(ROOT, 'sdk', 'thirdparty', 'xxHash'), source, *objects, '-o', out],
                       check=True, env=env)
    return out


if __name__ == '__main__':
    print(build(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'out', 'tools', 'dmc_ue3_shader_scan' + EXE)))
