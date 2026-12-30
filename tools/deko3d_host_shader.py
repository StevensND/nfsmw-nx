#!/usr/bin/env python3
"""banjo-nx (deko3d renderer, docs/deko3d-renderer.md section 5): one of Renut's host shaders for the deko3d back end.

    python tools/deko3d_host_shader.py --dxc dxc.exe --spirv-cross spirv-cross.exe --uam uam.exe
        --profile vs_6_0 --stem present_vs --src shaders/host/present_vs.hlsl --out host_shaders/present_vs.deko3d.h

DXC (SPIR-V, -DBANJO_DEKO3D, D3D clip space: no -fvk-invert-y), SPIRV-Cross (Vulkan GLSL 4.60), tools/deko3d_glsl.py,
uam (the default variant's DKSH). The header holds g_<stem>_deko3d: a plume::Deko3DShaderBlob (16 bytes: "BDK3", stage,
GLSL size, DKSH size), the GLSL, the DKSH. The build tools come from tools/deko3d_build_tools.sh.
Port 1920: the blob is stored as a zstd frame behind 16 bytes of its own ("BDKZ", the blob's size, the frame's, 1: made with
the dictionary shaders/host/host_shader_dictionary.h); a build without zstd stores it plain, and the program reads both.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import deko3d_glsl  # noqa: E402
import pack_bytes  # noqa: E402

STAGES = {'vs': ('vert', 0), 'gs': ('geom', 3), 'ps': ('frag', 4), 'cs': ('comp', 5)}

# pgr4-nx (2026-12-11, --bound): the push words a utility shader's textures come from (shaders/host/utility.hlsli's
# UtilityPush), and the binding each takes.
PUSH_TEXTURE_BINDINGS = {'g_Push.textureIndex': 0, 'floatBitsToUint(g_Push.param0)': 1,
                         'floatBitsToUint(g_Push.param1)': 2}


def bind_push_textures(glsl, src):
    """--bound: a utility shader's 2D textures, bindless by the push's words (sampler2D(dkh(T, S))), as BOUND ones:
    T from texture_index is binding 0 (dk_b0), from param0 binding 1, from param1 binding 2; S must be sampler_index.
    uam emits the short texture forms (TEXS, TLDS, TLD4S: coordinates in any registers) where each bindless one
    wanted moves into a register quad first (SMAA's passes and FXAA: 15-18 % of their instructions); the draw binds
    the push's slots with its sampler (record::BindFragmentTextures, a slot's sampler in bits 20 up). Anything else
    bindless left fails the build: the draw binds only those three."""
    alias = {}
    for m in re.finditer(r'\buint (_\d+) = (g_Push\.textureIndex|g_Push\.samplerIndex|'
                         r'floatBitsToUint\(g_Push\.param[01]\));', glsl):
        alias[m.group(1)] = m.group(2)
    used = set()

    def rep(m):
        t = alias.get(m.group(1).strip(), m.group(1).strip())
        s = alias.get(m.group(2).strip(), m.group(2).strip())
        if t not in PUSH_TEXTURE_BINDINGS or s != 'g_Push.samplerIndex':
            sys.exit(f'deko3d_host_shader: {src}: --bound: a texture not from the push ({m.group(0)})')
        used.add(PUSH_TEXTURE_BINDINGS[t])
        return f'dk_b{PUSH_TEXTURE_BINDINGS[t]}'

    out = re.sub(r'sampler2D\(dkh\(([^,()]+), ([^,()]+)\)\)', rep, glsl)
    rest = '\n'.join(l for l in out.split('\n') if not l.startswith('#define dkh('))
    if not used or 'dkh(' in rest or 'uvec2(uint(' in rest:
        sys.exit(f'deko3d_host_shader: {src}: --bound: bindless textures left')
    lines = out.split('\n')
    at = next(i for i, l in enumerate(lines) if l.startswith('layout(location') or l.startswith('void main'))
    lines[at:at] = [f'layout(binding = {k}) uniform sampler2D dk_b{k};' for k in sorted(used)]
    return '\n'.join(lines)


def clip_inputs(text):
    """Port 747 (Project G.E.C.K., 2026-11-30): an older SPIRV-Cross (a distribution's package) writes a geometry shader's
    clip-distance input as gl_ClipDistance[vertex][distance], which no GLSL compiler takes; the base's writes
    gl_in[vertex].gl_ClipDistance[distance], which this leaves as it is."""
    return re.sub(r'(?<![\w.])gl_ClipDistance\[([^\[\]]+)\]\[([^\[\]]+)\]', r'gl_in[\1].gl_ClipDistance[\2]', text)


def with_includes(glsl, folder):
    """Port 1341 (FSR 3.1, 2026-12-27): a line //#include "name" of a hand-written GLSL takes the file's text (beside it;
    uam has no includes). The text itself may have none."""
    def text(m):
        with open(os.path.join(folder, m.group(1)), encoding='utf-8') as f:
            return f.read().replace('\r\n', '\n').rstrip('\n')
    out = re.sub(r'^//#include "([\w.]+)"$', text, glsl, flags=re.M)
    if re.search(r'^\s*(//)?\s*#include\b', out, flags=re.M):
        sys.exit('deko3d_host_shader: an #include left')
    return out


# Port 1495 (host code round, 2026-12-27): what plume_deko3d.cpp (createShader, parseUsage) looks for in a shader's text.
READ_FROM_TEXT = ('gl_VertexID', 'gl_FragCoord', 'gl_ClipDistance', 'vec4 dk_vin(uint s)', 'SPIRV_CROSS_CONSTANT_ID_914',
                  'dk_alpha_pass(', '\n// banjo-', '\nlayout(location = ')


def small_text(glsl):
    """The same shader without indentation, empty lines and remarks (port 1495): the text is in the program and in memory for
    the variants uam makes on the console, and a quarter of it was SPIRV-Cross's indentation. Kept: "// banjo-" lines (read
    by plume) and remarks with a licence. The tokens and their order are the same, so uam's output is too; should a word that
    plume looks for appear another number of times, the text stays as it was."""
    out = []
    lines = glsl.split('\n')
    i = 0
    while i < len(lines):
        first = i
        while i < len(lines) and lines[i].lstrip().startswith('//') and not lines[i].startswith('// banjo-'):
            i += 1
        if i > first:
            if re.search(r'copyright|licen[cs]e', ' '.join(lines[first:i]), re.I):
                out += [line.strip() for line in lines[first:i]]
            continue
        line = lines[i].strip()
        i += 1
        if line and not line.startswith('// banjo-') and '/*' not in line and '*/' not in line:
            line = re.sub(r'\s*//.*', '', line)
        if line:
            out.append(line)
    text = '\n'.join(out) + '\n'
    return text if all(text.count(word) == glsl.count(word) for word in READ_FROM_TEXT) else glsl


def lost_end(dksh):
    """Port 1759 (2026-12-27): what is wrong with a DKSH's flow, or ''. uam lost the last block of a shader with a return after a
    loop in main() (Mesa's fault, mended in app/thirdparty/uam): no EXIT, and the jumps to it went to the shader's start, so the
    GPU ran for ever and the console had to be switched off. Looked at: is there an EXIT, does every jump land inside the code,
    and does none go to the shader's first instruction (a loop's start has at least its own PBK before it)."""
    _, _, control, code_size, programs, _ = struct.unpack_from('<6I', dksh, 0)
    kind, entry, _, consts, consts_size = struct.unpack_from('<5I', dksh, programs)
    start = control + entry + (0 if kind == 5 else 0x50)  # (a graphics stage's 0x50 bytes of header; 5: compute)
    end = control + (consts if consts_size else code_size)
    words = struct.unpack_from('<%dQ' % ((end - start) // 8), dksh, start)
    ends, wrong = False, []
    for i, w in enumerate(words):
        if i % 4 == 0:
            continue  # (three instructions behind each word of scheduling)
        op = w >> 52
        ends = ends or op == 0xE30
        if op in (0xE24, 0xE27, 0xE29, 0xE2A, 0xE2B):  # BRA, PRET, SSY, PBK, PCNT
            to = 8 * i + 8 + ((w >> 20 & 0xFFFFFF) ^ 0x800000) - 0x800000
            if to <= 8 or to >= 8 * len(words):
                wrong.append('a jump at 0x%x goes to 0x%x' % (8 * i, to))
    return '; '.join(([] if ends else ['no EXIT']) + wrong)


DICTIONARY = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                          'app/src/renut_engine/gpu/shaders/host/host_shader_dictionary.h')
PLAIN, PACKED = 0x334B4442, 0x5A4B4442  # "BDK3", "BDKZ"


def dictionary():
    """Port 1920: what the host shaders have in common (tools/pack_bytes.py --train); None: no zstd here, or no such file."""
    if not os.path.isfile(DICTIONARY):
        return None
    frame, size = pack_bytes.packed_array(DICTIONARY, 'g_host_shader_dictionary')
    d = pack_bytes.unpack(frame)
    return d if d is not None and len(d) == size else None


def packed_blob(blob):
    """Port 1920: a blob as the program holds it. Its text is for the variants uam makes on the console and its code for one copy into GPU
    memory: read once a start, or never. (The blob itself where there is no zstd.)"""
    d = dictionary()
    frame = pack_bytes.pack(blob, d)
    if frame is None:
        print('deko3d_host_shader: no zstd here (Python 3.14, the zstandard module or the program): the shader is stored plain')
        return blob
    if pack_bytes.unpack(frame, d) != blob:
        sys.exit('deko3d_host_shader: the shader does not come back from its packed form')
    out = struct.pack('<IIII', PACKED, len(blob), len(frame), 1 if d else 0) + frame
    return out if len(out) < len(blob) else blob


def plain_blob(path):
    """The blob ("BDK3") of a header this tool made, of either form."""
    with open(path, encoding='utf-8') as f:
        text = f.read()
    blob = bytes(int(x, 16) for x in re.findall(r'0x([0-9A-F]{2}),', text))
    magic, size, packed, with_dictionary = struct.unpack_from('<IIII', blob)
    if magic == PACKED:
        blob = pack_bytes.unpack(blob[16:16 + packed], dictionary() if with_dictionary else None)
        if blob is None or len(blob) != size:
            sys.exit(f'deko3d_host_shader: {path} does not unpack')
    return blob


def main():
    ap = argparse.ArgumentParser()
    # Port 837 (pes13-nx): --dxc takes a command (`wine dxc.exe` off Windows), not only a path.
    ap.add_argument('--dxc', nargs='+', required=True)
    for k in ('spirv-cross', 'uam', 'profile', 'stem', 'src', 'out'):
        ap.add_argument('--' + k, required=True)
    # pgr4-nx (2026-12-11): a hand-written deko3d GLSL (shaders/host/<stem>.deko3d.glsl) in place of the HLSL's DXC,
    # SPIRV-Cross and deko3d_glsl.py steps: written for uam (its banjo-dk line, bound textures, dk_h2op).
    ap.add_argument('--glsl')
    ap.add_argument('--bound', action='store_true')  # pgr4-nx (2026-12-11): bind_push_textures
    a = ap.parse_args()
    kind = a.profile[:2]
    if kind not in STAGES:
        sys.exit(f'deko3d_host_shader: profile {a.profile}')
    stage_name, stage = STAGES[kind]
    with tempfile.TemporaryDirectory() as tmp:
        spv = os.path.join(tmp, a.stem + '.spv')
        vk = os.path.join(tmp, a.stem + '.vk.glsl')
        dksh = os.path.join(tmp, a.stem + '.dksh')
        if a.glsl:
            glsl = with_includes(open(a.glsl, encoding='utf-8').read(), os.path.dirname(os.path.abspath(a.glsl)))
            if '// banjo-dk ' not in glsl:
                sys.exit(f'deko3d_host_shader: {a.glsl} has no banjo-dk line')
        else:
            r = subprocess.run([*a.dxc, '-T', a.profile, '-E', 'main', '-HV', '2021', '-all-resources-bound',
                                '-Wno-ignored-attributes', '-spirv', '-fvk-use-dx-layout', '-DBANJO_DEKO3D', a.src,
                                '-Fo', spv], capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit(f'deko3d_host_shader: DXC failed for {a.src}:\n{r.stdout}{r.stderr}')
            r = subprocess.run([a.spirv_cross, spv, '--version', '460', '--vulkan-semantics', '--relax-nan-checks',
                                '--output', vk], capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit(f'deko3d_host_shader: SPIRV-Cross failed for {a.src}:\n{r.stdout}{r.stderr}')
            vk_text = open(vk, encoding='utf-8').read()
            if stage_name == 'geom':
                vk_text = clip_inputs(vk_text)
            try:
                glsl, _ = deko3d_glsl.convert(vk_text, stage_name, deko3d_glsl.DEFAULT_UBO_MAP)
            except deko3d_glsl.Unsupported as e:
                sys.exit(f'deko3d_host_shader: {a.src}: {e}')
            if a.bound:
                glsl = bind_push_textures(glsl, a.src)
        glsl = small_text(glsl)  # port 1495
        glsl_path = os.path.join(tmp, a.stem + '.glsl')
        with open(glsl_path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(glsl)
        r = subprocess.run([a.uam, '-s', stage_name, '-o', dksh, glsl_path], capture_output=True, text=True)
        if r.returncode != 0 or not os.path.isfile(dksh):
            sys.exit(f'deko3d_host_shader: uam failed for {a.src}:\n{r.stdout}{r.stderr}')
        warnings = [l for l in (r.stdout + r.stderr).split('\n') if 'warning' in l.lower()]
        if warnings:
            sys.exit(f'deko3d_host_shader: uam warns for {a.src} (fix the shader):\n' + '\n'.join(warnings))
        code = open(dksh, 'rb').read()
        fault = lost_end(code)  # port 1759
        if fault:
            sys.exit(f'deko3d_host_shader: {a.src}: the compiled shader would never end ({fault}): the GPU would hang')
    text = glsl.encode('utf-8')
    blob = packed_blob(struct.pack('<IIII', PLAIN, stage, len(text), len(code)) + text + code)
    lines = [f'// Generated by tools/deko3d_host_shader.py from {os.path.basename(a.src)} ({a.profile}): '
             f'{len(text)} bytes of GLSL, {len(code)} bytes of DKSH, stored in {len(blob)}.',
             '#pragma once', '#include <cstdint>', f'static const uint8_t g_{a.stem}_deko3d[] = {{']
    for i in range(0, len(blob), 24):
        lines.append('    ' + ', '.join(f'0x{b:02X}' for b in blob[i:i + 24]) + ',')
    lines.append('};')
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out + '.tmp', 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    os.replace(a.out + '.tmp', a.out)


if __name__ == '__main__':
    main()
