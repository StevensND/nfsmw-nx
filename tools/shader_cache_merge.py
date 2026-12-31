#!/usr/bin/env python3
"""Port 1137 (Enslaved-NX's tool of the same name, 2026-12-26): adds the shaders of a small shader_cache.cpp (XenosRecomp run on
a few new containers: a title update's or a DLC's) to a big one, so the big one's thousands are not translated again
(Enslaved: 204 of a title update over 22,395).

  python tools/shader_cache_merge.py BIG/shader_cache.cpp SMALL/shader_cache.cpp OUT/shader_cache.cpp
Reads the .dxil.zst / .spirv.zst beside each and writes OUT's own (Python 3.14's compression.zstd, or the zstandard module).
A shader both have stays BIG's. Both must come from the same build of XenosRecomp with the same settings: a cache's texts
follow the translator's version, and only the table's layout can be checked here (g_shaderCacheLayout).
"""
import os
import re
import sys

ENTRY = re.compile(r'^\t\{ 0x([0-9A-F]+), (\d+), (\d+), (\d+), (\d+), (.*), (\d+), (\d+), (\d+), (\d+), (0x[0-9A-F]+) \},$')
ARRAYS = ('g_shaderCacheEntries', 'g_shaderVertexInputs', 'g_shaderLiterals')


def codec():
    """(compress, decompress)"""
    try:
        from compression import zstd
        return lambda b: zstd.compress(b, level=6), zstd.decompress
    except ImportError:
        pass
    try:
        import zstandard
    except ImportError:
        sys.exit('shader_cache_merge: needs Python 3.14 (compression.zstd) or the zstandard module')
    return (lambda b: zstandard.ZstdCompressor(level=6).compress(b),
            lambda b: zstandard.ZstdDecompressor().decompressobj().decompress(b))


def read(path, decompress):
    """(the source, its arrays' lines (one element a line), its blobs by kind)"""
    text = open(path, encoding='utf-8').read()
    arrays = {}
    for name in ARRAYS:
        m = re.search(r'^\w+ %s\[\] = \{\n(.*?)^\};' % name, text, re.S | re.M)
        if not m:
            sys.exit(f'shader_cache_merge: {path}: no {name}: not a cache of this XenosRecomp')
        arrays[name] = lines = [l for l in m[1].splitlines() if l.strip()]
        if any(not (l.startswith('\t{ ') and l.endswith(' },')) for l in lines):
            sys.exit(f'shader_cache_merge: {path}: {name} has more than one element on a line')
    if any(not ENTRY.match(l) for l in arrays['g_shaderCacheEntries']):
        sys.exit(f'shader_cache_merge: {path}: an entry of another layout')
    layout = re.search(r'g_shaderCacheLayout = (\d+);', text)
    blobs = {}
    for kind in ('dxil', 'spirv'):
        size = re.search(rf'g_{kind}CacheDecompressedSize = (\d+);', text)
        if not size:
            continue  # (a build without DXIL)
        blob = f'{path}.{kind}.zst'
        if not os.path.isfile(blob):
            sys.exit(f'shader_cache_merge: no {blob} (written with BANJO_SHADER_CACHE_LIST=1? run XenosRecomp without it)')
        blobs[kind] = bytearray(decompress(open(blob, 'rb').read()))
        if len(blobs[kind]) != int(size[1]):
            sys.exit(f'shader_cache_merge: {blob} holds {len(blobs[kind])} bytes, the source says {size[1]}')
    return text, arrays, blobs, layout and layout[1]


def merge(big, small, out):
    """How many shaders were added, and how many the result has; nothing written when there is none to add."""
    compress, decompress = codec()
    text, a, blobs, layout = read(big, decompress)
    _, b, more, small_layout = read(small, decompress)
    if layout != small_layout or set(blobs) != set(more):
        sys.exit(f'shader_cache_merge: the two caches differ in layout ({layout}, {small_layout}) or kinds '
                 f'({sorted(blobs)}, {sorted(more)}): made by different builds of XenosRecomp')
    entries = {int(ENTRY.match(l)[1], 16): l for l in a['g_shaderCacheEntries']}
    inputs, literals, added = len(a['g_shaderVertexInputs']), len(a['g_shaderLiterals']), 0
    for l in b['g_shaderCacheEntries']:
        h, dx, dn, so, sn, middle, v0, vn, l0, ln, flags = ENTRY.match(l).groups()
        if int(h, 16) in entries:
            continue
        at = {}
        for kind, offset, size in (('dxil', int(dx), int(dn)), ('spirv', int(so), int(sn))):
            at[kind] = len(blobs.get(kind, b''))
            if size and offset + size > len(more.get(kind, b'')):
                sys.exit(f'shader_cache_merge: {small}: shader {h} lies past the end of its {kind}')
            if size:
                blobs[kind] += more[kind][offset:offset + size]
        entries[int(h, 16)] = (f'\t{{ 0x{h}, {at["dxil"]}, {dn}, {at["spirv"]}, {sn}, {middle}, {int(v0) + inputs}, {vn}, '
                               f'{int(l0) + literals}, {ln}, {flags} }},')
        added += 1
    if not added:
        return 0, len(entries)
    # (each array's closing entry, which nothing indexes, stays where it was: the second's elements follow it)
    lines = {'g_shaderCacheEntries': [entries[h] for h in sorted(entries)],
             'g_shaderVertexInputs': a['g_shaderVertexInputs'] + b['g_shaderVertexInputs'],
             'g_shaderLiterals': a['g_shaderLiterals'] + b['g_shaderLiterals']}
    for name, l in lines.items():
        text = re.sub(r'(^\w+ %s\[\] = \{\n).*?(^\};)' % name, lambda m: m[1] + '\n'.join(l) + '\n' + m[2], text, count=1,
                      flags=re.S | re.M)
    for kind, blob in blobs.items():
        packed = compress(bytes(blob))
        open(f'{out}.{kind}.zst', 'wb').write(packed)
        text = re.sub(rf'(g_{kind}CacheCompressedSize = )\d+', rf'\g<1>{len(packed)}', text)
        text = re.sub(rf'(g_{kind}CacheDecompressedSize = )\d+', rf'\g<1>{len(blob)}', text)
        path = os.path.abspath(f'{out}.{kind}.zst').replace('\\', '/')
        text = re.sub(rf'#embed "[^"]*\.{kind}\.zst"', lambda _: f'#embed "{path}"', text)
    text = re.sub(r'(g_shaderCacheEntryCount = )\d+', rf'\g<1>{len(entries)}', text)
    open(out, 'w', encoding='utf-8', newline='\n').write(text)
    return added, len(entries)


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    added, total = merge(*sys.argv[1:4])
    print(f'shader_cache_merge: {added} added, {total} shaders' if added else
          f'shader_cache_merge: nothing to add ({total} shaders): {sys.argv[3]} not written')


if __name__ == '__main__':
    main()
