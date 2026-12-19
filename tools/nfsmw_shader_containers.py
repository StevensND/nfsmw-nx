#!/usr/bin/env python3
# nfsmw-nx (2026-12-02): NFSMW keeps its shaders in its data files, not in default.xex (tools/renut_shader_dump.py finds 0).
# It takes the folder with the 207 containers taken from the game data:
#   python tools/nfsmw_shader_containers.py <that folder> out/renut_shader_dump
# Copies NFSMW's containers (p_/v_NNNNNN.bin, whole) under the name the base's renderer looks up:
# {vs,ps}_<xxh3_64 of the container>.bin (tools/renut_shader_dump.py).
import os, struct, sys, xxhash
src, dst = sys.argv[1], sys.argv[2]
os.makedirs(dst, exist_ok=True)
n = {'vs': 0, 'ps': 0}
for f in sorted(os.listdir(src)):
    if not f.endswith('.bin'):
        continue
    d = open(os.path.join(src, f), 'rb').read()
    magic, virt, phys = struct.unpack_from('>III', d, 0)
    assert virt + phys == len(d), f
    kind = 'vs' if magic & 1 else 'ps'
    assert kind[0] == {'v': 'v', 'p': 'p'}[f[0]], (f, hex(magic))
    open(os.path.join(dst, '%s_%s.bin' % (kind, xxhash.xxh3_64_hexdigest(d))), 'wb').write(d)
    n[kind] += 1
print(n, len(os.listdir(dst)), 'en', dst)
