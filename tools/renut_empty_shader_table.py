#!/usr/bin/env python3
"""Writes app/out/renut_switch_release/shader_cache_switch.cpp with no shader in it, for a release build
(BANJO_RENUT_RELEASE_SHADERS) made without the game's shader containers.

The NRO then has to have the installer page's deko3d_glsl.bin beside it, as the released one: that package brings the
table of its shaders too (app/src/renut_engine/gpu/banjo_renut_deko3d.cpp InstalledShaderTable). A shader that is not in
the package is not drawn.

Usage: python tools/renut_empty_shader_table.py
"""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    header = open(os.path.join(ROOT, 'app/src/renut_engine/gpu/shaders/shader_cache.h'), encoding='utf-8').read()
    layout = re.search(r'constexpr uint32_t kShaderCacheLayout = (\d+);', header).group(1)
    out = os.path.join(ROOT, 'app', 'out', 'renut_switch_release', 'shader_cache_switch.cpp')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(f"""#include "shader_cache.h"
// tools/renut_empty_shader_table.py: no shader; deko3d_glsl.bin next to the NRO has the table.
ShaderCacheEntry g_shaderCacheEntries[] = {{ {{}} }};
ShaderVertexInput g_shaderVertexInputs[] = {{ {{}} }};
ShaderLiteral g_shaderLiterals[] = {{ {{}} }};
const uint8_t g_compressedDxilCache[] = {{0}};
const size_t g_dxilCacheCompressedSize = 0;
const size_t g_dxilCacheDecompressedSize = 0;
const uint8_t g_compressedSpirvCache[] = {{0}};
const size_t g_spirvCacheCompressedSize = 0;
const size_t g_spirvCacheDecompressedSize = 0;
const size_t g_shaderCacheEntryCount = 0;
extern const uint32_t g_shaderCacheLayout = {layout};
""")
    print(f'written: {out} (layout {layout}, no shaders)')


if __name__ == '__main__':
    main()
