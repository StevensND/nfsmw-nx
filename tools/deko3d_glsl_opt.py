#!/usr/bin/env python3
"""banjo-nx (2026-10-18, docs/deko3d-shader-optimisations.md): GLSL passes for uam, after tools/deko3d_glsl.py.

    python tools/deko3d_glsl_opt.py --in out/deko3d_shaders/glsl --out out/deko3d_shaders/glsl_opt [--passes a,b,...]
    python tools/deko3d_glsl_opt.py --list

uam is Mesa's GLSL compiler and nouveau's codegen (GLSL IR -> TGSI -> nv50 IR), not NIR: what NAK and the D3D
compilers fold for themselves it often leaves in. Each pass rewrites a form of SPIRV-Cross's output (of Renut's
XenosRecomp SPIR-V) into one that uam compiles to less code, with the same results. tools/deko3d_shader_stats.py
measures each (--passes there too). The passes and why are in PASSES below and in the document.

Only the game shaders (vs_/ps_<hash>.glsl) are rewritten; the text is what the console's uam compiles, so the
DKSH cache (tools/deko3d_variant_cache.py --glsl <out>) and the package (tools/deko3d_shader_package.py --glsl <out>)
take the output directory. Game data: the build tree only.
"""
import argparse
import os
import re
import types
import sys

# ---------------------------------------------------------------------------------------------------------------------
# helpers


def matching(text, open_index, open_ch, close_ch):
    depth = 0
    for i in range(open_index, len(text)):
        c = text[i]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return -1


def main_span(text):
    """(start, end) of main's body, or None."""
    m = re.search(r'\nvoid main\(\)\n\{', text)
    if not m:
        return None
    open_i = m.end() - 1
    close_i = matching(text, open_i, '{', '}')
    if close_i < 0:
        return None
    return open_i + 1, close_i


def insert_before_main(text, code):
    at = text.find('\nvoid main()')
    if at < 0:
        return text
    return text[:at + 1] + code + text[at + 1:]


def insert_globals(text, code):
    """After the #version line and the banjo-dk / extension / define lines that follow it."""
    lines = text.split('\n')
    k = 1
    while k < len(lines) and (lines[k].startswith('//') or lines[k].startswith('#extension') or
                              lines[k].startswith('#define dkh')):
        k += 1
    lines[k:k] = code.rstrip('\n').split('\n')
    return '\n'.join(lines)


def map_main(text, fn):
    span = main_span(text)
    if not span:
        return text
    a, b = span
    return text[:a] + fn(text[a:b]) + text[b:]


# ---------------------------------------------------------------------------------------------------------------------
# pass: sel — `c ? a : b` -> dk_sel(c, a, b)

SEL_TYPES = [('float', 'mix(b, a, c)'), ('vec2', 'mix(b, a, bvec2(c))'), ('vec3', 'mix(b, a, bvec3(c))'),
             ('vec4', 'mix(b, a, bvec4(c))'), ('int', 'mix(b, a, c)'), ('ivec2', 'mix(b, a, bvec2(c))'),
             ('ivec3', 'mix(b, a, bvec3(c))'), ('ivec4', 'mix(b, a, bvec4(c))'), ('uint', 'mix(b, a, c)'),
             ('uvec2', 'mix(b, a, bvec2(c))'), ('uvec3', 'mix(b, a, bvec3(c))'), ('uvec4', 'mix(b, a, bvec4(c))'),
             ('bool', 'mix(b, a, c)'), ('bvec2', 'mix(b, a, bvec2(c))'), ('bvec3', 'mix(b, a, bvec3(c))'),
             ('bvec4', 'mix(b, a, bvec4(c))')]
SEL_HELPERS = ''.join(f'{t} dk_sel(bool c, {t} a, {t} b) {{ return {body}; }}\n' for t, body in SEL_TYPES)

def _is_assignment(s, i):
    """The '=' at i is an assignment (=, +=, <<=, ...), not part of ==, !=, <= or >=."""
    if i + 1 < len(s) and s[i + 1] == '=':
        return False  # the first of '=='
    prev = s[i - 1] if i > 0 else ''
    if prev in ('=', '!'):
        return False  # '==' or '!='
    if prev in ('<', '>'):
        return i > 1 and s[i - 2] == prev  # '<<=' / '>>=' assign, '<=' / '>=' compare
    return True  # '=' or a compound assignment


def _ternary_at(s, q):
    """For the '?' at q: (start, colon, end) of the conditional expression, or None."""
    # condition: back to the enclosing bracket, a comma, an assignment, a ternary operator, or the statement start
    depth = 0
    i = q - 1
    while i >= 0:
        c = s[i]
        if c in ')]':
            depth += 1
        elif c in '([':
            if depth == 0:
                break
            depth -= 1
        elif depth == 0:
            if c in ',;{}?:':
                break
            if c == '=' and _is_assignment(s, i):
                break
        i -= 1
    start = i + 1
    if re.match(r'\s*return\b', s[start:q]):
        start = start + s[start:q].index('return') + len('return')
    # then-part: to the ':' that pairs with this '?'
    depth = 0
    pending = 0
    j = q + 1
    colon = -1
    while j < len(s):
        c = s[j]
        if c in '([':
            depth += 1
        elif c in ')]':
            depth -= 1
            if depth < 0:
                return None
        elif depth == 0:
            if c == '?':
                pending += 1
            elif c == ':':
                if pending == 0:
                    colon = j
                    break
                pending -= 1
            elif c in ',;':
                return None
        j += 1
    if colon < 0:
        return None
    # else-part: to the enclosing bracket's close, a comma, ';', or a ':' of an enclosing conditional
    depth = 0
    pending = 0
    k = colon + 1
    while k < len(s):
        c = s[k]
        if c in '([':
            depth += 1
        elif c in ')]':
            if depth == 0:
                break
            depth -= 1
        elif depth == 0:
            if c in ',;':
                break
            if c == '?':
                pending += 1
            elif c == ':':
                if pending == 0:
                    break
                pending -= 1
        k += 1
    return start, colon, k


def pass_sel(text):
    """Every conditional expression a select: uam turns a ?: whose operands are not plain expressions (another ?:, a
    vector) into an if/else (SSY, branches, SYNC and moves), and a mix with a bool selector into SEL/ICMP. The two
    operands of SPIRV-Cross's ?: are values SPIR-V's OpSelect computed both of anyway."""
    count = 0

    def body(s):
        nonlocal count
        lines = s.split('\n')
        for n, line in enumerate(lines):
            if '?' not in line or line.lstrip().startswith('#') or line.lstrip().startswith('//'):
                continue
            guard = 0
            while '?' in line and guard < 400:
                guard += 1
                done = False
                # the innermost first: a '?' whose three parts hold no other '?'
                for q in [m.start() for m in re.finditer(r'\?', line)]:
                    t = _ternary_at(line, q)
                    if t is None:
                        continue
                    start, colon, end = t
                    cond, a, b = line[start:q], line[q + 1:colon], line[colon + 1:end]
                    if '?' in cond or '?' in a or '?' in b:
                        continue
                    lead = cond[:len(cond) - len(cond.lstrip())]
                    trail = b[len(b.rstrip()):]
                    line = (line[:start] + lead + f'dk_sel({cond.strip()}, {a.strip()}, {b.strip()})' + trail +
                            line[end:])
                    count += 1
                    done = True
                    break
                if not done:
                    break
            lines[n] = line
        return '\n'.join(lines)

    out = map_main(text, body)
    if count:
        out = insert_before_main(out, SEL_HELPERS)
    return out


# ---------------------------------------------------------------------------------------------------------------------
# pass: alpha — the alpha test function as specialization constant 903

ALPHA_WORD = 'g_UboShared.v[34u].w'
ALPHA_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_903\n#define SPIRV_CROSS_CONSTANT_ID_903 0u\n#endif\n'
              'const uint g_banjoAlphaFunc = SPIRV_CROSS_CONSTANT_ID_903;\n'
              '#define DK_ALPHA_FUNC ((g_banjoAlphaFunc != 0u) ? (g_banjoAlphaFunc - 1u) : g_UboShared.v[34u].w)\n')


def pass_alpha(text):
    """The alpha test's compare function (SharedConstants.alpha_test_func) as specialization constant 903, its value
    + 1 (0: read at run time): the pipeline key has it (render/pipeline.cpp), so a draw without the alpha test (7,
    always) has no compare chain and no discard, and a pixel shader without discard and depth output keeps the GPU's
    early depth test (the SPH's kills_pixels bit is off). The early-alpha block (translator: the quad's alpha test
    before the texture fetches) folds away with it."""
    if ALPHA_WORD not in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b].replace(ALPHA_WORD, 'DK_ALPHA_FUNC')
    text = text[:a] + body + text[b:]
    return insert_before_main(text, ALPHA_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: scale1 — every texture and target at the console's resolution

SCALE_CHAIN_RE = re.compile(
    r'\((\w+) == 1u\) \? 0\.666666686534881591796875 : \(\(\1 == 2u\) \? 1\.5 : \(\(\1 == 3u\) \? 2\.0 : '
    r'\(\(\1 == 4u\) \? 3\.0 : \(\(\1 == 5u\) \? 4\.0 : \(\(\1 == 6u\) \? 6\.0 : '
    r'\(\(\1 == 7u\) \? 1\.33333337306976318359375 : 1\.0\)\)\)\)\)\)')
SCALE_CODE_RE = re.compile(r'^(\s*uint (_\d+) = )\(([^;]*?) >> 26u\) & 7u;$', re.M)
ROUND_RE = re.compile(r'roundEven\((vec[234])\((uvec[234])\(textureSize\(([\w]+, \d+)\)\)\) / vec[234]\(1\.0\)\)')
ROUNDTRIP_RE = re.compile(r'(uvec[234])\((vec[234])\(\1\(textureSize\(([\w]+, \d+)\)\)\)\)')
SCALE_WORD = 'uintBitsToFloat(g_UboShared.v[83u].z)'


def pass_scale1(text):
    """The deko3d renderer draws every texture at the console's scale (render/surfaces.cpp and graphics_options.cpp
    force 1x on deko3d): a texture word's scale code (bits 26-28) is 0. The per-texture scale divisor (a seven-way
    select on the code, before every sample with a texel offset and every texel-coordinate fetch) and the roundEven of
    size / 1 with its float and integer conversions go."""
    text = SCALE_CODE_RE.sub(lambda m: f'{m.group(1)}0u;', text)
    text = SCALE_CHAIN_RE.sub('1.0', text)
    text = ROUND_RE.sub(lambda m: f'{m.group(1)}({m.group(2)}(textureSize({m.group(3)})))', text)
    text = ROUNDTRIP_RE.sub(lambda m: f'{m.group(1)}(textureSize({m.group(3)}))', text)
    return text


# banjo-nx (2026-10-21, the internal resolutions): render_scale.h's codes 4 and 6 are the 3D image's scale in handheld and
# docked mode (3x and 6x were PC-only: the 4K resolution, ambient occlusion at twice the scene's), any height / 720 since
# package 36z2: the shaders read the heights from SharedConstants pad_1352[1] (v[84].w: handheld | docked << 16, set by
# render/draw.cpp for every draw). The shaders' factor chain (shader_common.h renutTextureScale, as SPIRV-Cross writes
# it) is rewritten to match; scale1 and fragscale are left out of a package for scaled targets.
SCALE_FACTOR_4 = '(float(g_UboShared.v[84u].w & 65535u) / 720.0)'
SCALE_FACTOR_6 = '(float(g_UboShared.v[84u].w >> 16u) / 720.0)'


def pass_scalecodes(text):
    """Codes 4 and 6 of every scale chain: the handheld and docked heights / 720 (render_scale.h)."""
    def chain(m):
        s = m.group(0)
        s = s.replace(f'(({m.group(1)} == 4u) ? 3.0 :', f'(({m.group(1)} == 4u) ? {SCALE_FACTOR_4} :')
        s = s.replace(f'(({m.group(1)} == 6u) ? 6.0 :', f'(({m.group(1)} == 6u) ? {SCALE_FACTOR_6} :')
        return s
    return SCALE_CHAIN_RE.sub(chain, text)


def pass_fragscale(text):
    """SharedConstants.resolution_scale is 1 on deko3d (1280x720 targets only): the gl_FragCoord / resolution_scale
    of every shader that reads the pixel position (the Xenos VPOS input: the depth of field, the screen-space
    shadows and effects) is gl_FragCoord, without its reciprocal and multiplies."""
    span = main_span(text)
    if span:
        a, b = span
        text = text[:a] + text[a:b].replace(SCALE_WORD, '1.0') + text[b:]
    return text


# ---------------------------------------------------------------------------------------------------------------------
# pass: alphamask — the generic alpha test as a bit test

ALPHA_HEAD = '!(dk_sel((DK_ALPHA_FUNC == 0u), false, (dk_sel((DK_ALPHA_FUNC == 1u), ('
ALPHA_CMP_RE = re.compile(r'^\(dk_sel\(\(DK_ALPHA_FUNC == 0u\), false, \(dk_sel\(\(DK_ALPHA_FUNC == 1u\), \((\S+) < (\S+)\), '
                          r'\(dk_sel\(\(DK_ALPHA_FUNC == 2u\), \(\1 == \2\), \(dk_sel\(\(DK_ALPHA_FUNC == 3u\), \(\1 <= \2\), '
                          r'\(dk_sel\(\(DK_ALPHA_FUNC == 4u\), \(\1 > \2\), \(dk_sel\(\(DK_ALPHA_FUNC == 5u\), \(\1 != \2\), '
                          r'\(dk_sel\(\(DK_ALPHA_FUNC == 6u\), \(\1 >= \2\), true\)\)[)]*$')
ALPHA_HELPER = ('bool dk_alpha_pass(uint f, float a, float r)\n{\n'
                '    // D3D compare functions are a mask: 1 less, 2 equal, 4 greater (0 never, 7 always); with a NaN only\n'
                '    // not-equal (5) and always (7) pass.\n'
                '    uint m = mix(mix(mix(5u, 2u, a == r), 4u, a > r), 1u, a < r);\n'
                '    return mix((f & m) != 0u, (f & 5u) == 5u, m == 5u);\n}\n')


def pass_alphamask(text):
    """The alpha test of a pipeline whose function is read at run time (constant 903 at 0: the generic pipeline a draw
    uses while its own is built, or banjo_deko3d_alpha_spec off): the seven-way compare chain (seven compares and
    selects) as the compare function's bit mask (D3D's functions are less | equal | greater bits). Runs after sel."""
    out = []
    pos = 0
    n = 0
    while True:
        at = text.find(ALPHA_HEAD, pos)
        if at < 0:
            out.append(text[pos:])
            break
        close = matching(text, at + 1, '(', ')')
        inner = text[at + 1:close + 1]  # the whole parenthesised chain after the '!'
        m = ALPHA_CMP_RE.match(inner)
        if close < 0 or not m:
            out.append(text[pos:at + 1])
            pos = at + 1
            continue
        out.append(text[pos:at])
        # Only where the function is read at run time: with constant 903 the chain folds to one compare (or to
        # nothing, and no discard, for 7), which the bit test would hide from uam (package 33 kept the discard).
        out.append(f'!((g_banjoAlphaFunc != 0u) ? {inner} : '
                   f'dk_alpha_pass(g_UboShared.v[34u].w, {m.group(1)}, {m.group(2)}))')
        pos = close + 1
        n += 1
    if not n:
        return text
    return insert_before_main(''.join(out), ALPHA_HELPER)


# ---------------------------------------------------------------------------------------------------------------------
# pass: pred — a condition known inside its own if

def pass_pred(text):
    """Inside `if (X) { ... }` (X a bool the block does not assign), an inner `if (X)` is `if (true)` and `if (!X)`
    `if (false)`, X anywhere else in the block is true (a bvec4(X) of a mix, a ?:), and the same in the else block
    the other way round. In the translator's predicated blocks the same predicate is tested again and again (the inner
    else blocks, their copies and the phis are dead), which Mesa's GLSL optimiser does not see."""
    span = main_span(text)
    if not span:
        return text
    a, b = span
    lines = text[a:b].split('\n')
    bools = set(re.findall(r'^\s*bool (_\d+)\b', text[a:b], re.M))
    if not bools:
        return text
    # the line of each block's closing brace, and the lines assigning each bool
    close_of = {}
    opened = []
    for n, line in enumerate(lines):
        st = line.strip()
        if st == '{':
            opened.append(n)
        elif (st == '}' or st.startswith('} while')) and opened:
            close_of[opened.pop()] = n
    assign_at = {}
    for n, line in enumerate(lines):
        for m in re.finditer(r'(?<![\w.])(_\d+)\s*=[^=]', line):
            if m.group(1) in bools:
                assign_at.setdefault(m.group(1), []).append(n)

    def stable(var, open_line):
        close = close_of.get(open_line, len(lines))
        return not any(open_line < k < close for k in assign_at.get(var, ()))

    stack = []      # (indent of the block's braces, var or None, value inside)
    pending = None  # (indent, var, value) of an if or else whose '{' comes next
    last_if = {}    # indent -> (var, value) of the if just closed (for its else)
    changed = 0
    for n, line in enumerate(lines):
        stripped = line.strip()
        indent = len(line) - len(line.lstrip())
        known = {var: val for _, var, val in stack if var is not None}
        m = re.match(r'^(\s*)(?:else )?if \((!?)(_\d+)\)$', line)
        if m and m.group(3) in known:
            val = known[m.group(3)] != (m.group(2) == '!')
            lines[n] = f'{m.group(1)}{"else " if stripped.startswith("else") else ""}if ({"true" if val else "false"})'
            changed += 1
        if m and m.group(3) in bools:
            pending = (indent, m.group(3), m.group(2) != '!')
            continue
        if stripped == 'else' and indent in last_if:
            var, val = last_if.pop(indent)
            pending = (indent, var, not val)
            continue
        if stripped == '{':
            if pending and pending[0] == indent and stable(pending[1], n):
                stack.append(pending)
            else:
                stack.append((indent, None, None))
            pending = None
            continue
        pending = None
        if stripped == '}' or stripped.startswith('} while'):
            if stack:
                ind, var, val = stack.pop()
                if var is not None and stripped == '}':
                    last_if[ind] = (var, val)
            continue
        last_if = {k: v for k, v in last_if.items() if k < indent}
        if known:
            def use(mm):
                v = mm.group(1)
                if v in known:
                    return 'true' if known[v] else 'false'
                return mm.group(0)
            new = re.sub(r'(?<![\w.])(_\d+)(?![\w\[])(?!\s*=[^=])', use, line)
            if new != line:
                lines[n] = new
                changed += 1
    if not changed:
        return text
    return text[:a] + '\n'.join(lines) + text[b:]


# ---------------------------------------------------------------------------------------------------------------------

# ---------------------------------------------------------------------------------------------------------------------
# pass: tess — the vertex shader's tessellation kind as specialization constant 904

TESS_WORD = 'g_UboShared.v[65u].x'
TESS_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_904\n#define SPIRV_CROSS_CONSTANT_ID_904 0u\n#endif\n'
             'const uint g_banjoTessKind = SPIRV_CROSS_CONSTANT_ID_904;\n'
             '#define DK_TESS_KIND ((g_banjoTessKind != 0u) ? (g_banjoTessKind - 1u) : g_UboShared.v[65u].x)\n')


def pass_tess(text):
    """SharedConstants.tessellation[0] (the patch kind: 0 for a draw that is not tessellated) as specialization
    constant 904, its value + 1 (0: read at run time): render/pipeline.cpp gives 1 to every pipeline whose key is not a
    tessellated draw's (per_instance_streams 0), so the vertex shader's patch-grid code (the domain point from the
    vertex index: square roots, divisions, the four kinds' branches) goes, and its registers with it. No new
    pipelines: the key decides it."""
    if TESS_WORD not in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    text = text[:a] + text[a:b].replace(TESS_WORD, 'DK_TESS_KIND') + text[b:]
    return insert_before_main(text, TESS_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: vsout — the vertex shader's outputs the pixel shader reads, as specialization constant 905

VSOUT_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_905\n#define SPIRV_CROSS_CONSTANT_ID_905 4294967295u\n#endif\n'
              'const uint g_banjoVsOutputs = SPIRV_CROSS_CONSTANT_ID_905;\n')
VSOUT_RE = re.compile(r'^layout\(location = (\d+)\) out (\w+) (\w+);$', re.M)


def pass_vsout(text):
    """Each write of a vertex shader output (layout location N) under `(g_banjoVsOutputs & (1u << N)) != 0u`,
    specialization constant 905: plume_deko3d gives a pipeline's vertex shader the locations its pixel shader reads (none
    for a depth-only pipeline: the shadow maps), so the outputs nothing reads, the arithmetic and the vertex fetches
    behind them go. An output the shader reads back is left alone."""
    outs = [(int(m.group(1)), m.group(3)) for m in VSOUT_RE.finditer(text) if int(m.group(1)) < 32]
    if not outs:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    wrapped = 0
    for loc, name in outs:
        uses = list(re.finditer(r'(?<![\w.])' + re.escape(name) + r'\b', body))
        writes = re.findall(r'^\s*' + re.escape(name) + r'(?:\.[xyzw]+)?\s*=[^=][^;]*;$', body, re.M)
        if not writes or len(writes) != len(uses):
            continue  # read back somewhere, or written in a form not handled: kept
        body = re.sub(r'^(\s*)(' + re.escape(name) + r'(?:\.[xyzw]+)?\s*=[^=][^;]*;)$',
                      lambda m: f'{m.group(1)}if ((g_banjoVsOutputs & {1 << loc}u) != 0u) {{ {m.group(2)} }}',
                      body, flags=re.M)
        wrapped += 1
    if not wrapped:
        return text
    text = text[:a] + body + text[b:]
    return insert_before_main(text, VSOUT_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# passes: vszero / pszero — an input its vertex shader writes as zero (constant 906)

ZERO_RE = re.compile(r'^(?:(?:vec[234])\()?0\.0\)?$')
# 2026-11-01: an interpolation qualifier may come first ("centroid in", XenosRecomp)
PSIN_RE = re.compile(r'^layout\(location = (\d+)\) (?:(?:centroid|sample|noperspective|flat) )?in (\w+) (\w+);$', re.M)
PSZERO_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_906\n#define SPIRV_CROSS_CONSTANT_ID_906 0u\n#endif\n'
               'const uint g_banjoPsZeroIn = SPIRV_CROSS_CONSTANT_ID_906;\n')


def pass_vszero(text):
    """Records in a `// banjo-vszero=0x...` line the outputs the vertex shader writes as zero (one write of 0.0 or
    vecN(0.0), nothing else touching it): plume_deko3d gives the pipeline's pixel shader those of its inputs as constant
    906 (pszero). Renut's vertex shaders write every output; the point coordinate (location 23) is zero except under
    the point-sprite geometry shader, and 2124 pixel shaders read it."""
    span = main_span(text)
    if not span:
        return text
    body = text[span[0]:span[1]]
    mask = 0
    for m in VSOUT_RE.finditer(text):
        loc, name = int(m.group(1)), m.group(3)
        if loc >= 32:
            continue
        uses = re.findall(r'(?<![\w.])' + re.escape(name) + r'\b', body)
        writes = re.findall(r'^\s*' + re.escape(name) + r' = ([^;]*);$', body, re.M)
        if len(uses) == 1 and len(writes) == 1 and ZERO_RE.match(writes[0].strip()):
            mask |= 1 << loc
    if not mask:
        return text
    lines = text.split('\n')
    lines.insert(1, f'// banjo-vszero=0x{mask:x}')
    return '\n'.join(lines)


def pass_pszero(text):
    """Each input read through `DK_IN_<name>`: `vecN(0.0)` when bit <location> of constant 906 is set (its vertex
    shader writes it as zero, vszero), else the input. The interpolation and what depends on it go."""
    ins = [(int(m.group(1)), m.group(2), m.group(3)) for m in PSIN_RE.finditer(text) if int(m.group(1)) < 32]
    if not ins:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    macros = ''
    for loc, typ, name in ins:
        if not re.search(r'(?<![\w.])' + re.escape(name) + r'\b', body):
            continue
        body = re.sub(r'(?<![\w.])' + re.escape(name) + r'\b', f'DK_IN_{name}', body)
        macros += (f'#define DK_IN_{name} (((g_banjoPsZeroIn & {1 << loc}u) != 0u) ? {typ}(0.0) : {name})\n')
    if not macros:
        return text
    text = text[:a] + body + text[b:]
    return insert_before_main(text, PSZERO_DECL + macros)


# ---------------------------------------------------------------------------------------------------------------------
# pass: bonerow — a relative constant read past the registers reads the zero register

BONEROW_RE = re.compile(r'mix\(vec4\(0\.0\), (g_Ubo(?:Vertex|Pixel))\.v\[min\((_\d+), 255u\)\], bvec4\(\2 < 256u\)\)')


def pass_bonerow(text):
    """Renut's relative constant reads (the bone rows of skinning: c[a0 + n]) are `index < 256 ? c[min(index, 255)] :
    0`, a select per component and a compare. The float constant uploads have a zero register 256 after the 256
    registers (render/upload_ring.h, kFloatConstantsUboBytes), so `c[min(index, 256)]` is the same value with no
    select: an index past the registers reads zeros."""
    out, n = BONEROW_RE.subn(lambda m: f'{m.group(1)}.v[min({m.group(2)}, 256u)]', text)
    if not n:
        return text
    for block in set(m.group(1) for m in BONEROW_RE.finditer(text)):
        out = re.sub(r'(uniform type_ConstantBuffer_RenutUboFloat\n\{\n\s*vec4 v\[)256(\];\n\} ' + block + ';)',
                     r'\g<1>257\2', out)
    return out


# ---------------------------------------------------------------------------------------------------------------------
# pass: predmul — a predicated scale by one value

PREDMUL_RE = re.compile(r'mix\((_\d+(?:\.[xyzw]+)?), \1 \* (_\d+\.([xyzw])\3{1,3}|vec[234]\([0-9.e+-]+\)), '
                        r'bvec([234])\((_\d+)\)\)')


def pass_predmul(text):
    """The translator's predicated vector multiply by one scalar (a broadcast swizzle or a constant):
    `mix(a, a * k, bvec3(p))` (three multiplies and three selects) is `a * mix(vec3(1.0), k, bvec3(p))`: the selects
    are of the same two values, one select. Exact: a * 1.0 is a (uam's multiplies keep denormals; only a NaN's payload
    may change)."""
    def rep(m):
        n = m.group(4)
        return f'({m.group(1)} * mix(vec{n}(1.0), {m.group(2)}, bvec{n}({m.group(5)})))'
    return map_main(text, lambda body: PREDMUL_RE.sub(rep, body))


# ---------------------------------------------------------------------------------------------------------------------
# pass: sext — a signed bitfield as one extract

SEXT_RE = re.compile(r'int\(\(\((_\d+) >> (\d+)u\) & (\d+)u\) << (\d+)u\) >> (\d+)')


def pass_sext(text):
    """The vertex fetch's signed fields (10:10:10:2 normals, signed shorts): `int(((x >> s) & m) << k) >> k`, a shift,
    a mask, a shift and an arithmetic shift, is `bitfieldExtract(int(x), s, n)` (one BFE; GLSL's extract of an int
    sign-extends from bit n - 1, as the shift pair does). Only when m is n low bits and k = 32 - n."""
    def rep(m):
        x, sh, mask, k1, k2 = m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5))
        n = mask.bit_length()
        if mask != (1 << n) - 1 or k1 != k2 or k1 != 32 - n or sh + n > 32 or n == 0:
            return m.group(0)
        return f'bitfieldExtract(int({x}), {sh}, {n})'
    return map_main(text, lambda body: SEXT_RE.sub(rep, body))


# ---------------------------------------------------------------------------------------------------------------------
# pass: bool01 — a select of the two constants of a type is a conversion

BOOL01 = {('1.0', '0.0'): 'float({c})', ('0.0', '1.0'): 'float(!({c}))', ('1u', '0u'): 'uint({c})',
          ('0u', '1u'): 'uint(!({c}))', ('1', '0'): 'int({c})', ('0', '1'): 'int(!({c}))',
          ('true', 'false'): '({c})', ('false', 'true'): '(!({c}))'}


def pass_bool01(text):
    """`c ? 1.0 : 0.0` is float(c) (one FSET; the select is a compare and two moves), and the same for 0.0 / 1.0, the
    integers and the bools: the translator's predicates turned into numbers (setp results, the Xenos kill and pred
    instructions) are written so."""
    count = 0

    def body(s):
        nonlocal count
        lines = s.split('\n')
        for n, line in enumerate(lines):
            if '?' not in line:
                continue
            guard = 0
            while guard < 200:
                guard += 1
                done = False
                for q in [m.start() for m in re.finditer(r'\?', line)]:
                    t = _ternary_at(line, q)
                    if t is None:
                        continue
                    start, colon, end = t
                    cond, x, y = line[start:q], line[q + 1:colon].strip(), line[colon + 1:end].strip()
                    form = BOOL01.get((x, y))
                    if form is None or '?' in cond:
                        continue
                    lead = cond[:len(cond) - len(cond.lstrip())]
                    trail = line[colon + 1:end][len(line[colon + 1:end].rstrip()):]
                    line = line[:start] + lead + form.format(c=cond.strip()) + trail + line[end:]
                    count += 1
                    done = True
                    break
                if not done:
                    break
            lines[n] = line
        return '\n'.join(lines)

    return map_main(text, body)


# ---------------------------------------------------------------------------------------------------------------------
# pass: earlyhoist — the main body's first texture region ahead of Renut's early alpha test

EARLY_IF_RE = re.compile(r'\n([ \t]*)if \(DK_ALPHA_FUNC != 7u\)\n[ \t]*\{')
ASSIGNED_RE = re.compile(r'\b(_\d+)(?:\.[xyzw]+)?\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)')


def _next_statement(body, at):
    """(start, end) of the statement at 'at' (after blanks): a simple one up to its ';', or a `do { ... } while(false);`;
    None for anything else (if, for, a block, the end of the enclosing block)."""
    n = len(body)
    i = at
    while i < n and body[i] in ' \t\n':
        i += 1
    if i >= n or body[i] == '}':
        return None
    if re.match(r'do\s*\{', body[i:i + 8]):
        open_i = body.index('{', i)
        close_i = matching(body, open_i, '{', '}')
        if close_i < 0:
            return None
        m = re.match(r'\s*while\s*\(\s*false\s*\)\s*;', body[close_i + 1:])
        if not m:
            return None
        return i, close_i + 1 + m.end()
    if re.match(r'(if|for|while|switch|return|discard|break|continue|else)\b', body[i:]) or body[i] == '{':
        return None
    depth = 0
    for j in range(i, n):
        c = body[j]
        if c in '({[':
            depth += 1
        elif c in ')}]':
            depth -= 1
            if depth < 0:
                return None
        elif c == ';' and depth == 0:
            return i, j + 1
        elif c == '{':
            return None
    return None


def pass_earlyhoist(text):
    """Renut's early alpha test (a quad whose pixels all fail is discarded before the main body) computes the alpha as
    the main body does, and the main body's first region then fetches the same textures through the same uniform
    branches (the fur shader: a texture array or a 2D texture by a constant-buffer bit). uam's value numbering
    replaces what an equivalent dominating computation already did, so the main body's region goes first: its
    statements up to its first `do { } while(false)` (pure: no discard, no output, nothing the early test assigns), when
    that region fetches a texture the early test also fetches. uam then finds the early test's alpha in the region's
    results and drops the early copy; were the two not equivalent, the region would only run earlier (pure code).
    Specialization constant 907 (1 by default; banjo_deko3d_early_hoist off gives 0) picks the place: the region is
    written at both, its top-level declarations ahead of the first."""
    changed = []

    def body(b):
        m = EARLY_IF_RE.search(b)
        if not m:
            return b
        open_i = b.index('{', m.end() - 1)
        close_i = matching(b, open_i, '{', '}')
        if close_i < 0:
            return b
        early = b[m.start() + 1:close_i + 1]
        stmts = []
        at = close_i + 1
        while True:
            st = _next_statement(b, at)
            if not st:
                return b
            stmts.append(st)
            at = st[1]
            if b[st[0]:st[0] + 2] == 'do':
                break
            if len(stmts) > 12:
                return b
        start, end = stmts[0][0], stmts[-1][1]
        region = b[start:end]
        if re.search(r'\b(discard|return)\b|\bout_var_|gl_FragDepth|\bdFd[xy]|\bfwidth', region):
            return b
        # nothing the early test assigns (declared before it) may be read by the region
        declared_in_early = set(re.findall(r'\b(?:float|int|uint|bool|[biu]?vec[234]|mat[234])\s+(_\d+)\b', early))
        assigned = {v for v in ASSIGNED_RE.findall(early)} - declared_in_early
        if assigned & set(re.findall(r'\b_\d+\b', region)):
            return b
        # worth it only when the region fetches what the early test fetches
        tex_region = set(re.findall(r'\btexture\w*\((dk_tex_b\d+)', region))
        tex_early = set(re.findall(r'\btexture\w*\((dk_tex_b\d+)', early))
        if not (tex_region & tex_early):
            return b
        indent = m.group(1)
        # the region's top-level declarations go ahead of both places; in each it assigns
        decls, inner = [], []
        for a0, a1 in stmts:
            st = b[a0:a1]
            d = re.match(r'((?:float|int|uint|bool|[biu]?vec[234]|mat[234])\s+)(_\d+)\s*(=|;)', st)
            if not d and re.match(r'(const\s+)?(float|int|uint|bool|[biu]?vec[234]|mat[234]|[biu]?vec\d|\w+\s+_\d+\s*\[)\b',
                                  st):
                return b  # a declaration this does not split (const, array): left where it is
            if d:
                decls.append(f'{d.group(1)}{d.group(2)};')
                st = '' if d.group(3) == ';' else st[len(d.group(1)):]
            if st:
                inner.append(st)
        inner_text = ('\n' + indent + '    ').join(x.replace('\n', '\n    ') for x in inner)

        def place(cond):
            return f'{indent}if (g_banjoEarlyHoist {cond} 0u)\n{indent}{{\n{indent}    {inner_text}\n{indent}}}'

        changed.append(True)
        head = ''.join(f'{indent}{d}\n' for d in decls)
        return (b[:m.start() + 1] + head + place('!=') + '\n' + b[m.start() + 1:close_i + 1] + '\n' + place('==') +
                b[end:])
    out = map_main(text, body)
    if changed:
        out = insert_globals(out, '#ifndef SPIRV_CROSS_CONSTANT_ID_907\n#define SPIRV_CROSS_CONSTANT_ID_907 1u\n#endif\n'
                                  'const uint g_banjoEarlyHoist = SPIRV_CROSS_CONSTANT_ID_907;\n')
    return out


# ---------------------------------------------------------------------------------------------------------------------
# pass: ifmerge — consecutive ifs on the same unchanged condition variable as one

IF_VAR_RE = re.compile(r'\n([ \t]*)if \((!?)(_\d+)\)\n\1\{')
DECL_ONLY_RE = re.compile(r'\n([ \t]*)(?:float|int|uint|bool|[biu]?vec[234]|mat[234]) _\d+;')


def _if_end(b, m):
    """For an if matched by IF_VAR_RE: (then body, else body or None, end index)."""
    open_i = b.index('{', m.end() - 1)
    close_i = matching(b, open_i, '{', '}')
    if close_i < 0:
        return None
    then_body = b[open_i + 1:close_i]
    indent = m.group(1)
    em = re.match(r'\n' + re.escape(indent) + r'else\n' + re.escape(indent) + r'\{', b[close_i + 1:])
    if not em:
        return then_body, None, close_i + 1
    eo = close_i + 1 + em.end() - 1
    ec = matching(b, eo, '{', '}')
    if ec < 0:
        return None
    return then_body, b[eo + 1:ec], ec + 1


def pass_ifmerge(text):
    """SPIRV-Cross writes Renut's per-pixel branches as one if per value: the fur shader's shadow cascades test `_678`
    in four ifs in a row and `_914` in three (each its own branches and, the condition being per pixel, its own
    reconvergence: SSY, BRA, SYNC). Two ifs at the same level on the same condition variable (or its negation, the
    same both times), with only declarations between them and nothing in the first assigning the variable, are one if:
    the first's then and the second's then, the first's else and the second's else, in that order (the same statements
    run in the same order on each path). The declarations go ahead of the first."""
    def body(b):
        pos = 0
        while True:
            m = IF_VAR_RE.search(b, pos)
            if not m:
                return b
            first = _if_end(b, m)
            if not first:
                pos = m.end()
                continue
            then1, else1, end1 = first
            indent, neg, var = m.group(1), m.group(2), m.group(3)
            # declarations only between
            at = end1
            decls = []
            while True:
                dm = DECL_ONLY_RE.match(b, at)
                if not dm or dm.group(1) != indent:
                    break
                decls.append(b[at + 1:dm.end()].strip())
                at = dm.end()
            m2 = IF_VAR_RE.match(b, at)
            assigned = re.compile(r'\b' + re.escape(var) + r'\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)')
            if (not m2 or m2.group(1) != indent or m2.group(2) != neg or m2.group(3) != var or
                    assigned.search(then1) or (else1 is not None and assigned.search(else1))):
                pos = m.end()
                continue
            second = _if_end(b, m2)
            if not second:
                pos = m.end()
                continue
            then2, else2, end2 = second
            merged = (''.join(f'\n{indent}{d}' for d in decls) +
                      f'\n{indent}if ({neg}{var})\n{indent}{{{then1.rstrip()}{then2.rstrip()}\n{indent}}}')
            if else1 is not None or else2 is not None:
                merged += f'\n{indent}else\n{indent}{{{(else1 or "").rstrip()}{(else2 or "").rstrip()}\n{indent}}}'
            b = b[:m.start()] + merged + b[end2:]
            pos = m.start()  # a third may follow
    return map_main(text, body)


# ---------------------------------------------------------------------------------------------------------------------
# pass: dowhile — `do { ... break; } while(false)` early exits as if / else

DO_RE = re.compile(r'\n([ \t]*)do\n\1\{')
LOOP_START_RE = re.compile(r'(do|for|while|switch)\b')


def _statements(body):
    """The top-level statements of a block's text: (start, end) spans; None when it has one this does not parse."""
    out = []
    i, n = 0, len(body)
    while True:
        while i < n and body[i] in ' \t\n':
            i += 1
        if i >= n:
            return out
        if body[i] == '{':
            j = matching(body, i, '{', '}')
            if j < 0:
                return None
            out.append((i, j + 1))
            i = j + 1
            continue
        m = re.match(r'(if|for|while|switch)\s*\(', body[i:])
        if m:
            p0 = i + m.end() - 1
            p1 = matching(body, p0, '(', ')')
            if p1 < 0:
                return None
            k = p1 + 1
            while k < n and body[k] in ' \t\n':
                k += 1
            if k >= n or body[k] != '{':
                return None
            e = matching(body, k, '{', '}')
            if e < 0:
                return None
            end = e + 1
            if m.group(1) == 'if':
                em = re.match(r'\s*else\b', body[end:])
                while em:
                    k = end + em.end()
                    while k < n and body[k] in ' \t\n':
                        k += 1
                    if body.startswith('if', k):  # else if: one more if statement
                        q0 = body.index('(', k)
                        q1 = matching(body, q0, '(', ')')
                        k = q1 + 1
                        while k < n and body[k] in ' \t\n':
                            k += 1
                    if k >= n or body[k] != '{':
                        return None
                    e = matching(body, k, '{', '}')
                    if e < 0:
                        return None
                    end = e + 1
                    em = re.match(r'\s*else\b', body[end:])
            out.append((i, end))
            i = end
            continue
        if body.startswith('do', i) and re.match(r'do\s*\{', body[i:]):
            k = body.index('{', i)
            e = matching(body, k, '{', '}')
            if e < 0:
                return None
            m2 = re.match(r'\s*while\s*\([^;]*\)\s*;', body[e + 1:])
            if not m2:
                return None
            out.append((i, e + 1 + m2.end()))
            i = e + 1 + m2.end()
            continue
        depth = 0
        j = i
        while j < n:
            c = body[j]
            if c in '([':
                depth += 1
            elif c in ')]':
                depth -= 1
            elif c == '{':
                return None
            elif c == ';' and depth == 0:
                break
            j += 1
        if j >= n:
            return None
        out.append((i, j + 1))
        i = j + 1


def _breaks_outside_loops(text):
    """break / continue statements of 'text' that are not inside a nested loop or switch (they would leave ours)."""
    found = 0
    i = 0
    while True:
        m = re.search(r'\b(break|continue|do|for|while|switch)\b', text[i:])
        if not m:
            return found
        k = i + m.start()
        w = m.group(1)
        if w in ('break', 'continue'):
            found += 1
            i = k + len(w)
            continue
        # a nested loop or switch: skip its body (and a do's `while (...);`)
        b = text.find('{', k)
        if b < 0:
            return found + 1
        e = matching(text, b, '{', '}')
        if e < 0:
            return found + 1
        i = e + 1
        if w == 'do':
            wm = re.match(r'\s*while\s*\([^;]*\)\s*;', text[i:])
            if wm:
                i += wm.end()


def pass_dowhile(text):
    """SPIRV-Cross writes the early exits of Renut's shaders (the texture-array choice, the early alpha test, the main
    body's three fog / colour paths) as `do { ...; if (c) { ...; break; } ...; break; } while(false);`: uam compiles it
    as a loop (PBK, BRK, a loop for the value numbering of 2.26). When its breaks are only the last statement of ifs at
    its top level (no else) and its last statement, it is if / else: `if (c) { A } else { rest }`, in a block of its
    own. The same statements run on each path in the same order."""
    def convert(body):
        stmts = _statements(body)
        if stmts is None:
            return None
        pieces = []
        for idx, (a, b) in enumerate(stmts):
            st = body[a:b]
            ls = body.rfind('\n', 0, a) + 1
            ind = body[ls:a] if not body[ls:a].strip() else ''
            last = idx == len(stmts) - 1
            if st.strip() == 'break;':
                if not last:
                    return None
                pieces.append(('end', None))
                continue
            if st.startswith('if'):
                p0 = st.index('(')
                p1 = matching(st, p0, '(', ')')
                k = st.index('{', p1)
                e = matching(st, k, '{', '}')
                inner = st[k + 1:e]
                rest = st[e + 1:].strip()
                istmts = _statements(inner)
                if istmts and inner[istmts[-1][0]:istmts[-1][1]].strip() == 'break;' and not rest:
                    head = inner[:istmts[-1][0]]
                    if _breaks_outside_loops(head):
                        return None
                    pieces.append(('exit', (ind, st[:p1 + 1], head)))
                    continue
            if _breaks_outside_loops(st):
                return None
            pieces.append(('stmt', ind + st))
        if any(k == 'end' for k, _ in pieces[:-1]):
            return None
        # nest from the last exit outwards
        out = ''
        for kind, val in reversed(pieces):
            if kind == 'end':
                continue
            if kind == 'stmt':
                out = val + '\n' + out
            else:
                ind, cond, head = val
                out = f'{ind}{cond}\n{ind}{{{head.rstrip()}\n{ind}}}\n{ind}else\n{ind}{{\n{out}{ind}}}\n'
        return out

    def body(b):
        pos = 0
        while True:
            m = DO_RE.search(b, pos)
            if not m:
                return b
            open_i = b.index('{', m.end() - 1)
            close_i = matching(b, open_i, '{', '}')
            if close_i < 0:
                return b
            wm = re.match(r'\s*while\s*\(\s*false\s*\)\s*;', b[close_i + 1:])
            if not wm:
                pos = m.end()
                continue
            inner = b[open_i + 1:close_i]
            if 'continue' in inner and _breaks_outside_loops(inner) and re.search(r'\bcontinue\b', inner):
                pos = m.end()
                continue
            new = convert(inner)
            if new is None:
                pos = m.end()
                continue
            ind = m.group(1)
            b = b[:m.start()] + f'\n{ind}{{\n' + new + f'{ind}}}' + b[close_i + 1 + wm.end():]  # its own block
            pos = m.start()
    return map_main(text, body)


# ---------------------------------------------------------------------------------------------------------------------
# pass: selsame — a select inside a select on the same condition

def _split_args(text):
    """Top-level comma-separated arguments of 'text' (the inside of a call's parentheses)."""
    out, depth, start = [], 0, 0
    for i, c in enumerate(text):
        if c in '([':
            depth += 1
        elif c in ')]':
            depth -= 1
        elif c == ',' and depth == 0:
            out.append(text[start:i])
            start = i + 1
    out.append(text[start:])
    return out


def _unparen(e):
    e = e.strip()
    while e.startswith('(') and matching(e, 0, '(', ')') == len(e) - 1:
        e = e[1:-1].strip()
    return e


def pass_selsame(text):
    """Renut's lights select each term on the light's flag twice: `dk_sel(c, (dk_sel(c, exp2(a), b)), d)`. With the same
    condition text, the inner select's other value can never be chosen: `dk_sel(c, x, d)` (and `dk_sel(c, a, dk_sel(c, x,
    y))` is `dk_sel(c, a, y)`). The conditions are variables or pure expressions (no calls with effects in GLSL)."""
    def body(b):
        changed = True
        while changed:
            changed = False
            out, pos = [], 0
            for m in re.finditer(r'\bdk_sel\(', b):
                if m.start() < pos:
                    continue
                o = m.end() - 1
                c = matching(b, o, '(', ')')
                if c < 0:
                    continue
                args = _split_args(b[o + 1:c])
                if len(args) != 3:
                    continue
                cond = args[0].strip()
                new = list(args)
                for k, keep in ((1, 1), (2, 2)):
                    inner = _unparen(args[k])
                    if inner.startswith('dk_sel(') and matching(inner, 6, '(', ')') == len(inner) - 1:
                        ia = _split_args(inner[7:-1])
                        if len(ia) == 3 and ia[0].strip() == cond:
                            new[k] = ' (' + ia[keep].strip() + ')'
                if new != args:
                    out.append(b[pos:m.start()])
                    out.append('dk_sel(' + ','.join(new) + ')')
                    pos = c + 1
                    changed = True
            if changed:
                out.append(b[pos:])
                b = ''.join(out)
        return b
    return map_main(text, body)


# ---------------------------------------------------------------------------------------------------------------------
# pass: txq — a texture's level-0 size from the texture size buffer instead of a texture query

TXQ_RE = re.compile(r'textureSize\((dk_tex_b(\d+)), 0\)')
TXQ_TYPES = {'sampler2D': ('ivec2', 'xy'), 'samplerCube': ('ivec2', 'xy'), 'sampler2DArray': ('ivec3', 'xyz'),
             'sampler3D': ('ivec3', 'xyz')}
TXQ_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_908\n#define SPIRV_CROSS_CONSTANT_ID_908 1u\n#endif\n'
            'const uint g_banjoTxq = SPIRV_CROSS_CONSTANT_ID_908;\n'
            'layout(binding = 3, std140) uniform type_DkTexSize\n{\n    uvec4 v[64];\n} g_UboTexSize;\n'
            'bool g_dkTxqBad = false;\n'
            'ivec2 dk_txq_check(ivec2 c, ivec2 q) { g_dkTxqBad = g_dkTxqBad || any(notEqual(c, q)); return q; }\n'
            'ivec3 dk_txq_check(ivec3 c, ivec3 q) { g_dkTxqBad = g_dkTxqBad || any(notEqual(c, q)); return q; }\n')


def pass_txq(text):
    """A texture query of level 0 (`textureSize(t, 0)`: Renut's half-texel offsets, the stacked textures' layer count)
    is a texture instruction per pixel, as costly as a fetch in the texture unit: A5E2 (the second heaviest pixel shader
    of the console's profile) runs 4 fetches and 4 queries a pixel over the whole screen. The size of each queried
    binding comes from the texture size buffer instead (UBO binding 3, entry k for binding k), which plume deko3d fills
    from the view it wrote into the descriptor (Deko3DDescriptorSet::imageSizes) and updates when it changes; the
    banjo-dk line gets txq=<binding mask> and UBO bit 3. Specialization constant 908: 1 (default) the buffer, 0 the
    query as before (banjo_deko3d_txq_constants off), 2 both, the query's value used and the pixel magenta where the two
    differ (banjo_deko3d_txq_verify: the GPU checks plume's sizes). Pixel shaders only."""
    if 'textureSize(' not in text or 'g_banjoTxq' in text:
        return text
    types = {m.group(2): m.group(1) for m in re.finditer(r'uniform (\w+) dk_tex_b(\d+);', text)}
    mask = 0

    def repl(m):
        nonlocal mask
        b = m.group(2)
        t = TXQ_TYPES.get(types.get(b, ''))
        if not t or int(b) >= 32:
            return m.group(0)
        mask |= 1 << int(b)
        vec, comps = t
        c = f'{vec}(g_UboTexSize.v[{b}u].{comps})'
        q = m.group(0)
        return f'((g_banjoTxq == 1u) ? {c} : ((g_banjoTxq == 2u) ? dk_txq_check({c}, {q}) : {q}))'

    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = TXQ_RE.sub(repl, text[a:b])
    if not mask:
        return text
    # The verify variant: magenta where a size differed (before main's closing brace).
    if 'out_var_SV_Target0' in text:
        body = body.rstrip() + '\n    if (g_banjoTxq == 2u && g_dkTxqBad)\n    {\n' \
               '        out_var_SV_Target0 = vec4(1.0, 0.0, 1.0, 1.0);\n    }\n'
    text = text[:a] + body + text[b:]
    text = insert_before_main(text, TXQ_DECL)

    def header(m):
        line = m.group(0)
        ubo = re.search(r'ubo=0x([0-9a-fA-F]+)', line)
        if ubo:
            line = line.replace(ubo.group(0), 'ubo=0x%x' % (int(ubo.group(1), 16) | 8))
        return line + ' txq=0x%x' % mask
    return re.sub(r'^// banjo-dk [^\n]*', header, text, count=1, flags=re.M)


# ---------------------------------------------------------------------------------------------------------------------
# pass: earlyz — depth and stencil tested before the shader where the draw writes neither

EARLYZ_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_909\n#define SPIRV_CROSS_CONSTANT_ID_909 0u\n#define DK_EARLY_Z 0\n'
               '#else\n#define DK_EARLY_Z 1\n#endif\n#if DK_EARLY_Z\nlayout(early_fragment_tests) in;\n#endif\n')


def pass_earlyz(text):
    """A pixel shader that discards (the alpha test, Renut's early alpha test of a quad) has its SPH's kills_pixels
    bit, and the GPU may then test depth after it: every covered pixel runs the shader, also those the depth test
    rejects. Where the draw writes neither depth nor stencil (blended draws: the fur shells, particles), testing first
    gives the same pixels: the discard has nothing to undo, and nothing counts samples (the renderer has no occlusion
    queries). Specialization constant 909 = 1 (render/pipeline.cpp, banjo_deko3d_early_z: depth writes and stencil off
    in the key) declares `layout(early_fragment_tests)`; its default 0 leaves the shader as it was. The constant is
    tested by the preprocessor: plume writes `#define SPIRV_CROSS_CONSTANT_ID_909 1u` ahead of the text."""
    if 'discard' not in text or 'gl_FragDepth' in text or 'SPIRV_CROSS_CONSTANT_ID_909' in text:
        return text
    return insert_globals(text, EARLYZ_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: plainfetch — a fetch's sign, gamma and exponent code dropped where the draw's fetch words have none
# (sasrt-nx, 2026-11-08, the GPU round after the move to the ultimate base: sasrt_gpu_plain_fetches, constant 926)

PLAINFETCH_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_926\n#define SPIRV_CROSS_CONSTANT_ID_926 0u\n#endif\n'
                   'const uint g_sasrtPlainFetch = SPIRV_CROSS_CONSTANT_ID_926;\n')
# asura-nx (v1.0.0): plainfetch and fetchconv also take the forms newer SPIRV-Cross output has (((x & 15u) | (y & 7u))
# == 0u, (x | y) == 0u, an unmasked >> 16u / >> 13u read whose uses only take the low bits). The same values, so the
# same pixels, on more shaders. ASURA_GLSL_FETCH_FORMS=0: the forms as before (the base's pass below, unchanged).
FETCH_FORMS = os.environ.get('ASURA_GLSL_FETCH_FORMS', '1') != '0'
_PF_COND = (r'(?:!\(\((_\d+) \| (_\d+)\) != 0u\)'
            r'|\(\((_\d+) & 15u\) \| \((_\d+) & 7u\)\) == 0u'
            r'|\((_\d+) \| (_\d+)\) == 0u'
            r'|(_\d+))')
_PF_BLOCK = re.compile(r'bool (_\d+);\s*if \(' + _PF_COND + r'\)\s*\{\s*\1 = (_\d+) != 0;\s*\}\s*else\s*\{\s*\1 = true;\s*\}')
_PF_P_RE = re.compile(
    r'bool (_\d+) = (?:'
    r'!\(\((_\d+) \| (_\d+)\) != 0u\)'
    r'|\(\((_\d+) & 15u\) \| \((_\d+) & 7u\)\) == 0u'
    r'|\((_\d+) \| (_\d+)\) == 0u);'
)
_PF_ALIAS_15 = re.compile(r'uint (_\d+) = (_\d+) & 15u;')
_PF_ALIAS_7 = re.compile(r'uint (_\d+) = (_\d+) & 7u;')
_PF_SIGNS_1 = re.compile(r'uint (_\d+) = \(g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 16u\) & 15u;')
_PF_SIGNS_RAW = re.compile(r'uint (_\d+) = g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 16u;')
_PF_GAMMA_1 = re.compile(r'uint (_\d+) = \(g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 13u\) & 7u;')
_PF_GAMMA_RAW = re.compile(r'uint (_\d+) = g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 13u;')
_PF_EXP_RE = re.compile(r'int (_\d+) = int\(g_UboShared\.v\[(\d+)u\]\.([xyzw]) << 6u\) >> 26;')


def _pf_byte(m):
    return int(m.group(2)) * 16 + 'xyzw'.index(m.group(3)) * 4


def pass_plainfetch(text):
    """Renut's texture fetches apply Xenos' per-fetch-constant signs and gamma (SharedConstants.sampler_indices bits
    13-19: v[24 + r / 4]) and the exponent adjust (texture_indices bits 20-25: v[r / 4] for a 2D fetch) to the texel in
    a block that runs only when the fetch constant has any; for every other fetch the block is skipped and the texel is
    used as it is. Constant 926, bit r: the draw's words for fetch constant r have none of the three, so the block's
    condition is false at compile time and uam drops it."""
    if 'SPIRV_CROSS_CONSTANT_ID_926' in text or '>> 16u' not in text:
        return text
    is_vertex = re.search(r'\bgl_Position\b', text) is not None  # vivapinata-nx (2026-11-12): vertex shaders too
    p_map = {m.group(1): (m.group(2) or m.group(4) or m.group(6), m.group(3) or m.group(5) or m.group(7))
             for m in _PF_P_RE.finditer(text)}
    a15_map = {m.group(1): m.group(2) for m in _PF_ALIAS_15.finditer(text)}
    a7_map = {m.group(1): m.group(2) for m in _PF_ALIAS_7.finditer(text)}
    signs_map = {}
    for rx in (_PF_SIGNS_1, _PF_SIGNS_RAW):
        for m in rx.finditer(text):
            signs_map[m.group(1)] = m
    gamma_map = {}
    for rx in (_PF_GAMMA_1, _PF_GAMMA_RAW):
        for m in rx.finditer(text):
            gamma_map[m.group(1)] = m
    exp_map = {m.group(1): m for m in _PF_EXP_RE.finditer(text)}
    edits = []
    for m in _PF_BLOCK.finditer(text):
        b = m.group(1)
        x = m.group(2) or m.group(4) or m.group(6)
        y = m.group(3) or m.group(5) or m.group(7)
        p, e = m.group(8), m.group(9)
        if p:
            pair = p_map.get(p)
            if not pair:
                continue
            x, y = pair
        ms = signs_map.get(x) or signs_map.get(a15_map.get(x, ''))
        mg = gamma_map.get(y) or gamma_map.get(a7_map.get(y, ''))
        me = exp_map.get(e)
        if not (ms and mg and me):
            continue
        sb, gb, eb = _pf_byte(ms), _pf_byte(mg), _pf_byte(me)
        r = (sb - 384) // 4
        if sb != gb or not 384 <= sb < 512 or eb >= 384 or eb % 128 != 4 * r:
            continue
        gate = f'((g_sasrtPlainFetch >> {r}u) & 1u) == 0u'
        if text[:ms.start()].rstrip().endswith(SK_MARK) or is_vertex:
            gate = f'(!g_vivaRound || {gate})'
        edits.append((m.end(), f'\n    {b} = {b} && {gate};'))
    if not edits:
        return text
    for at, code in reversed(edits):
        text = text[:at] + code + text[at:]
    text = insert_globals(text, PLAINFETCH_DECL)
    return with_viva_round(text) if '(!g_vivaRound || ' in text else text


# ---------------------------------------------------------------------------------------------------------------------
# pass: fetchconv — a fetch's sign, gamma and exponent words as constants of the draw (sasrt-nx, 2026-11-09, the fifth GPU
# round: sasrt_gpu_fetch_conversion_spec, constants 950-957)

_FC_SIGNS = re.compile(r'^(\s*uint (_\d+) = )(\(g_UboShared\.v\[(2[4-7])u\]\.([xyzw]) >> 16u\) & 15u);$', re.M)
_FC_SIGNS_RAW = re.compile(r'^(\s*uint (_\d+) = )(g_UboShared\.v\[(2[4-7])u\]\.([xyzw]) >> 16u);$', re.M)
_FC_GAMMA = re.compile(r'^(\s*uint (_\d+) = )(\(g_UboShared\.v\[(2[4-7])u\]\.([xyzw]) >> 13u\) & 7u);$', re.M)
_FC_GAMMA_RAW = re.compile(r'^(\s*uint (_\d+) = )(g_UboShared\.v\[(2[4-7])u\]\.([xyzw]) >> 13u);$', re.M)
_FC_EXP = re.compile(r'^(\s*int (_\d+) = )(int\(g_UboShared\.v\[([0-3])u\]\.([xyzw]) << 6u\) >> 26);$', re.M)
# sasrt-nx (2026-11-09, sasrt_gpu_fetch_exp_3d_spec): the 3D (v[8 + r / 4]) and cube (v[16 + r / 4]) words' exponent
# ssasr-nx (2026-11-30, ssasr_gpu_fetch_conversion_hi): fetch constants 8-15 too (v[26-27], v[2-3], v[10-11], v[18-19])
_FC_EXP3 = re.compile(r'^(\s*int (_\d+) = )(int\(g_UboShared\.v\[(8|9|10|11|16|17|18|19)u\]\.([xyzw]) << 6u\) >> 26);$', re.M)
# Port 569 (2026-12-06, render/texture_int_rule.h): an integer number format's field, the sampler word's bits 5-12 (shader_common.h
# RENUT_INT_FIELD). The conversion word's bit 13 (render/draw.cpp SasrtSpecWordsOf) says the draw's word has one; a known
# fetch without one reads 0, so renutSigns' integer branch folds away and the block is the code it was before the port.
_FC_INT = re.compile(r'^(\s*uint (_\d+) = )(\(g_UboShared\.v\[(2[4-7])u\]\.([xyzw]) >> 5u\) & 255u);$', re.M)

# Port 2007 (scconv-nx, 2026-12-26): the same field where the compiler shares its shift with the first channel's bit
# (`_a = WORD >> 5u; _b = _a & 255u; ... _a & 1u`): 3133 places in 358 of that game's shaders read the word at run time.
_FC_INT_SHIFT = re.compile(r'^(\s*uint (_\d+) = )(g_UboShared\.v\[(2[4-7])u\]\.([xyzw]) >> 5u);$', re.M)


def _fc_id(r):
    """Fetch constant r's conversion word: 950 + r (sasrt-nx, r < 8), 1300 + r (ssasr-nx, 8-15)."""
    return 950 + r if r < 8 else 1300 + r


# Port 861 (watchdogs-nx 6382280f, its `_fc_raw_uses_ok`): the allowed-use patterns below began with '^', and Pattern.match(text, pos)
# does not treat pos as a line start: '^' holds only at the text's start or after a newline, so after a variable's name it
# never did, and a raw >> 16u / >> 13u read with ANY use was refused (the fold of the unmasked forms ran only for a read
# nobody used). RENUT_GLSL_FETCHCONV_RAW=0: the old answer (refuse when there is any use) for a package made as before.
FETCHCONV_RAW = os.environ.get('RENUT_GLSL_FETCHCONV_RAW', '1') != '0'
_FC_RAW_ALLOW_SIGNS = re.compile(r'(?: & (?:15|1|2|4|8)u\b| >> [123]u\) & 1u)')
_FC_RAW_ALLOW_GAMMA = re.compile(r'(?: & (?:7|1|2|4)u\b| >> [12]u\) & 1u)')


def _fc_raw_uses_ok(text, decl_end, var, is_signs):
    """Ensure raw shifted variable only has its low 4 (signs) or low 3 (gamma) bits read."""
    pat = re.compile(r'\b' + re.escape(var) + r'\b')
    allow = _FC_RAW_ALLOW_SIGNS if is_signs else _FC_RAW_ALLOW_GAMMA
    for u in pat.finditer(text, decl_end):
        if not FETCHCONV_RAW or not allow.match(text, u.end()):
            return False
    return True



def _fc_decl(r):
    c = _fc_id(r)
    return (f'#ifndef SPIRV_CROSS_CONSTANT_ID_{c}\n#define SPIRV_CROSS_CONSTANT_ID_{c} 0u\n#endif\n'
            f'const uint g_sasrtConv{r} = SPIRV_CROSS_CONSTANT_ID_{c};\n'
            f'const bool g_sasrtConvKnown{r} = (g_sasrtConv{r} >> 15u) != 0u;\n')


def pass_fetchconv(text):
    """Renut's fetch code reads fetch constant r's signs (sampler_indices[r] bits 16-19: v[24 + r / 4]), gamma (bits 13-15)
    and, for a 2D fetch, the exponent adjust (texture_indices[0][r] bits 20-25: v[r / 4]), and applies each to each
    channel through selects among the conversions: every conversion is computed for every channel where any applies.
    Constant 950 + r (fetch constant r < 8; render/draw.cpp SasrtSpecWordsOf [12]-[15]): bit 15 set, the draw's three
    words in bits 0-3, 4-6 and 7-12; each read of them becomes the constant, so the selects fold to the conversions this
    draw's texture has on the channels that have them, and the block's condition to false where none (as pass plainfetch,
    which it runs after). Default 0: each read as it was. Same values: the same pixels.
    ssasr-nx (2026-11-30, ssasr_gpu_fetch_conversion_hi, A/B 306): fetch constants 8-15 as well, constant 1300 + r (the
    conversion word), 1316 + r (the 3D exponent), 1332 + r (the cube exponent): render/draw.cpp [20]-[27]. SSASR's pixel
    shaders sample fetch constant 12 (its stacked shadow texture) about 25 times a pixel."""
    if 'g_sasrtConvKnown' in text or ('>> 16u' if FETCH_FORMS else '>> 16u) & 15u;') not in text:
        return text
    used = set()

    def slot(m, base):
        return (int(m.group(4)) - base) * 4 + 'xyzw'.index(m.group(5))

    def signs(m):
        r = slot(m, 24)
        if r >= 16:
            return m.group(0)
        used.add(r)
        return f'{m.group(1)}g_sasrtConvKnown{r} ? (g_sasrtConv{r} & 15u) : ({m.group(3)});'

    def signs_raw(m):
        r = slot(m, 24)
        if r >= 16 or not _fc_raw_uses_ok(text, m.end(), m.group(2), True):  # port 461: 8-15 too
            return m.group(0)
        used.add(r)
        return f'{m.group(1)}g_sasrtConvKnown{r} ? (g_sasrtConv{r} & 15u) : ({m.group(3)});'

    def gamma(m):
        r = slot(m, 24)
        if r >= 16:
            return m.group(0)
        used.add(r)
        return f'{m.group(1)}g_sasrtConvKnown{r} ? ((g_sasrtConv{r} >> 4u) & 7u) : ({m.group(3)});'

    def gamma_raw(m):
        r = slot(m, 24)
        if r >= 16 or not _fc_raw_uses_ok(text, m.end(), m.group(2), False):  # port 461: 8-15 too
            return m.group(0)
        used.add(r)
        return f'{m.group(1)}g_sasrtConvKnown{r} ? ((g_sasrtConv{r} >> 4u) & 7u) : ({m.group(3)});'

    def exp(m):
        r = slot(m, 0)
        if r >= 16:
            return m.group(0)
        used.add(r)
        return f'{m.group(1)}g_sasrtConvKnown{r} ? (int(g_sasrtConv{r} << 19u) >> 26) : ({m.group(3)});'

    used3 = set()

    def exp3(m):
        v = int(m.group(4))
        cube = v >= 16
        r = (v - (16 if cube else 8)) * 4 + 'xyzw'.index(m.group(5))
        if r >= 16:
            return m.group(0)
        cid = ((966 if cube else 958) if r < 8 else (1332 if cube else 1316)) + r
        used3.add(cid)
        return f'{m.group(1)}((g_sasrtExp{cid} >> 7u) != 0u) ? (int(g_sasrtExp{cid} << 26u) >> 26) : ({m.group(3)});'

    text = _FC_SIGNS.sub(signs, text)
    if FETCH_FORMS:  # asura-nx
        text = _FC_SIGNS_RAW.sub(signs_raw, text)
    text = _FC_GAMMA.sub(gamma, text)
    if FETCH_FORMS:
        text = _FC_GAMMA_RAW.sub(gamma_raw, text)
    text = _FC_EXP.sub(exp, text)
    text = _FC_EXP3.sub(exp3, text)

    def intfield(m):  # port 569
        r = slot(m, 24)
        if r >= 16:
            return m.group(0)
        used.add(r)
        return (f'{m.group(1)}g_sasrtConvKnown{r} ? ((((g_sasrtConv{r} >> 13u) & 1u) != 0u) ? ({m.group(3)}) : 0u) : '
                f'({m.group(3)});')

    text = _FC_INT.sub(intfield, text)
    # Port 2007: a shared shift, only where every use masks it to bits of the field (above it lie other fields)
    shifts = {m.group(2) for m in _FC_INT_SHIFT.finditer(text)}
    if shifts:
        uses, masked = {}, {}
        for m in re.finditer(r'\b(_\d+)\b( & (\d+)u\b)?', text):
            if m.group(1) in shifts:
                uses[m.group(1)] = uses.get(m.group(1), 0) + 1
                alone = not re.search(r'(?:[-+*/%<>] |[-~!])$', text[max(m.start() - 2, 0):m.start()])
                masked[m.group(1)] = masked.get(m.group(1), 0) + (alone and m.group(3) is not None and int(m.group(3)) < 256)
        text = _FC_INT_SHIFT.sub(
            lambda m: intfield(m) if uses[m.group(2)] == masked[m.group(2)] + 1 else m.group(0), text)
    if not used and not used3:
        return text
    # vivapinata-nx (2026-11-12, A/B 150): a samplerk read (its line after SK_MARK) takes the known word only with 975
    text, marked = re.subn(r'(' + re.escape(SK_MARK) + r'\n[ \t]*uint _\d+ = )g_sasrtConvKnown(\d+) \?',
                           r'\1(g_vivaRound && g_sasrtConvKnown\2) ?', text)
    decl = ''.join(_fc_decl(r) for r in sorted(used))
    decl += ''.join(f'#ifndef SPIRV_CROSS_CONSTANT_ID_{c}\n#define SPIRV_CROSS_CONSTANT_ID_{c} 0u\n#endif\n'
                    f'const uint g_sasrtExp{c} = SPIRV_CROSS_CONSTANT_ID_{c};\n' for c in sorted(used3))
    text = insert_globals(text, decl)
    return with_viva_round(text) if marked else text


# ---------------------------------------------------------------------------------------------------------------------
# pass: pcfgather — port 1173 (mf2_nx, MasaGratoR, 2026-12-26, its GatherPass): four point taps of
# one texture's 2x2 footprint as one gather (a shadow map filtered by hand: getWeights2D and four taps)

_PG_FETCH = re.compile(r'^([ \t]*)vec4 (_\d+) = (texture|textureLod)\(dk_tex_b(\d+), (.+)\);$', re.M)
_PG_TAP = re.compile(r'^(.+) \+ \(vec2\((-?[01]\.5)(?:, (-?[01]\.5))?\) / (.+)\)$')
# textureGather's order (GLSL 8.9.4): x (i0, j1), y (i1, j1), z (i1, j0), w (i0, j0)
_PG_COMP = {('-0.5', '0.5'): 'x', ('0.5', '0.5'): 'y', ('0.5', '-0.5'): 'z', ('-0.5', '-0.5'): 'w'}
# Port 2056: a 4x4 square of taps is four such footprints, two texels apart: offset -> (footprint, its offset in it)
_PG_WIDE = {'-1.5': (0, '-0.5'), '-0.5': (0, '0.5'), '0.5': (1, '-0.5'), '1.5': (1, '0.5')}


def _pg_block_of(text, a, b):
    """For main's body: position -> the start of the innermost '{' (by a list of (position, block) changes)."""
    marks, stack = [(a, a)], [a]
    for i in range(a, b):
        c = text[i]
        if c == '{':
            stack.append(i)
            marks.append((i, i))
        elif c == '}' and len(stack) > 1:
            stack.pop()
            marks.append((i, stack[-1]))
    positions = [m[0] for m in marks]
    import bisect
    return lambda at: marks[bisect.bisect_right(positions, at) - 1][1]


def _pg_only_x(text, name, seen=None):
    """Every read of the vec4 takes its .x alone, following whole copies `_m = name;` into variables read the same way."""
    seen = set() if seen is None else seen
    if name in seen:
        return True
    if len(seen) > 8:
        return False
    seen.add(name)
    for m in re.finditer(r'(?<![\w.])' + name + r'\b', text):
        line_a = text.rfind('\n', 0, m.start()) + 1
        line = text[line_a:text.find('\n', m.end())]
        rest = text[m.end():m.end() + 3]
        if re.match(r'\.x(?![xyzw])', rest):
            continue
        if re.fullmatch(r'\s*vec4 ' + name + r'(;| = .*)', line) and text[line_a:m.start()].strip() == 'vec4':
            continue  # its declaration
        if re.match(r'\s*' + name + r' = ', line) and text[line_a:m.start()].strip() == '':
            continue  # an assignment to it (the sign block's answer)
        copy = re.fullmatch(r'\s*(?:vec4 )?(_\d+) = ' + name + r';', line)
        if copy and _pg_only_x(text, copy.group(1), seen):
            continue
        return False
    return True


def _pg_stable(text, expr):
    """The expression's variables keep one value: shader inputs, constant buffers, and temporaries never written after
    their declaration (`type _n = ...;`)."""
    for n in set(re.findall(r'(?<![\w.])([A-Za-z_]\w*)', expr)):
        if re.fullmatch(r'_\d+', n):
            if len(re.findall(r'^\s*\w+ ' + n + r' = ', text, re.M)) != 1:
                return False
            if re.search(r'^\s*' + n + r'(?:\.[xyzw]+|\[[^\]]*\])* (?:[-+*/|&^]|<<|>>)?= ', text, re.M):
                return False
        elif n.startswith(('in_var_', 'DK_IN_in_var_')):
            if re.search(r'^\s*' + n + r'(?:\.[xyzw]+)? = ', text, re.M):
                return False
        elif n not in ('g_UboPixel', 'g_UboShared', 'v', 'vec2', 'vec3', 'vec4', 'x', 'y', 'z', 'w', 'u', 'clamp', 'fract'):
            return False
    return True


def pass_pcfgather(text):
    """Four fetches `texture(t, C + (O / S))` of one 2D texture with the offsets O = (+-0.5, +-0.5) texel, read as .x alone
    (a depth map's), with one C and one S (the texture's size), in one block: a shadow filter written by hand. Where the
    draw says the fetch constant is point sampled at level 0 of a texture at 1x (the conversion word's bit 14, constant 950 + r /
    1300 + r; render/pcf_gather_rule.h), the four are the four texels of one footprint, which one textureGather returns.
    Which footprint: textureGather rounds its position to 1/256 of a texel, so near a texel's edge (the last 1/512) it would take the
    next footprint where the taps (and the shader's own weights, fract(C * S - 0.5)) still take this one: a seam of wrong texels.
    So the gather is made at the footprint's own centre, (floor(C * S - 0.5) + 1) / S, half a texel from the next footprint
    on every side: the same floor the weights take. Wrap, mirror and clamp act on each texel of a gather as on a tap.
    The taps' own positions, C + O / S, are each rounded to a float: within some 2^-13 of a texel's edge two taps of one
    pixel can fall on one texel, and only there the gather may differ from them (there it agrees with the weights). Not
    the same bits everywhere, so off by default (renut_pcf_gather). Without the bit (the default): the fetches as they were.
    Port 2056 (brazuca-nx, xsaja, 2026-12-28; the soft shadow of EA's football games, 16 of up to 32 reads a pixel): sixteen taps at every
    pair of +-0.5 and +-1.5 texel are four gathers, at the centres floor(C * S - 0.5) and two texels on, each way, by the same rule."""
    span = main_span(text)
    head = re.search(r'^// banjo-dk .*\btexb=(\S+)', text, re.M)
    if not span or not head or 'g_dkPcf' in text or 'vec2(' not in text:
        return text
    slots = {}
    for e in head.group(1).split(','):
        p = [int(x) for x in e.split(':')]
        slots[p[0]] = (p[1], p[2], p[3] if len(p) > 3 else 0)
    flat = set(re.findall(r'uniform sampler2D dk_tex_b(\d+);', text))
    a, b = span
    block_of = _pg_block_of(text, a, b)
    groups = {}
    for m in _PG_FETCH.finditer(text, a, b):
        arg, lod = m.group(5), ''
        if m.group(3) == 'textureLod':
            arg, _, lod = arg.rpartition(', ')
        t = _PG_TAP.match(arg)
        if not t or m.group(4) not in flat:
            continue
        o = (t.group(2), t.group(3) or t.group(2))
        groups.setdefault((m.group(4), t.group(1), t.group(4), lod, block_of(m.start())), []).append((o, m))
    edits, used, serial = [], set(), 0
    first_free = max([int(n) for n in re.findall(r'(?<![\w.])_(\d+)\b', text)], default=0) + 1
    for (k, c, s, lod, _), taps in groups.items():
        offsets = {t[0] for t in taps}
        wide = len(taps) == 16 and len(offsets) == 16  # (every pair of the four offsets: port 2056)
        if not wide and (len(taps) != 4 or offsets != set(_PG_COMP)):
            continue
        word, sampler, variant = slots.get(int(k), (999, 0, 0))
        # a 2D fetch constant r < 16's own words, through its own filters (0) or point ones the shader names (2, 3)
        if word % 4 or word >= 64 or sampler != 384 + word or variant not in (0, 2, 3):
            continue
        # the size the offsets are divided by: this texture's (its query names a binding of the same texture word)
        size_text = s
        if re.fullmatch(r'_\d+', s):
            d = re.search(r'^\s*vec2 ' + s + r' = (.*);$', text, re.M)
            size_text = d.group(1) if d else ''
        sizes = set(re.findall(r'textureSize\(dk_tex_b(\d+), 0\)', size_text)) | set(re.findall(r'g_UboTexSize\.v\[(\d+)u\]', size_text))
        if len(sizes) != 1 or slots.get(int(next(iter(sizes))), (998,))[0] != word:
            continue
        if not (_pg_stable(text, c) and (s == size_text or _pg_stable(text, s))):
            continue
        if not all(_pg_only_x(text[a:b], t[1].group(2)) for t in taps):
            continue
        r = word // 4
        used.add(r)
        taps.sort(key=lambda t: t[1].start())
        # named as SPIRV-Cross names its temporaries: the passes after this one follow values by such names
        g, size = f'_{first_free + 2 * serial}', f'_{first_free + 2 * serial + 1}'
        serial += 1
        if wide:
            quads = {(x, y): f'_{first_free + 2 * serial + x + 2 * y}' for y in (0, 1) for x in (0, 1)}
            serial += 2
        for i, (o, m) in enumerate(taps):
            ind, name = m.group(1), m.group(2)
            code = ''
            if wide:
                (qx, ox), (qy, oy) = _PG_WIDE[o[0]], _PG_WIDE[o[1]]
                own, comp = quads[qx, qy], _PG_COMP[ox, oy]
            else:
                own, comp = g, _PG_COMP[o]
            if i == 0 and wide:
                code = (''.join(f'{ind}vec4 {q} = vec4(0.0);\n' for q in quads.values()) + f'{ind}if (g_dkPcf{r})\n{ind}{{\n'
                        f'{ind}    vec2 {size} = {s};\n{ind}    vec2 {g} = floor((({c}) * {size}) - vec2(0.5));\n'
                        + ''.join(f'{ind}    {q} = textureGather(dk_tex_b{k}, ({g} + vec2({2 * x}.0, {2 * y}.0)) / {size});\n'
                                  for (x, y), q in quads.items()) + f'{ind}}}\n')
            elif i == 0:
                code = (f'{ind}vec4 {g} = vec4(0.0);\n{ind}if (g_dkPcf{r})\n{ind}{{\n'
                        f'{ind}    vec2 {size} = {s};\n'
                        f'{ind}    {g} = textureGather(dk_tex_b{k}, (floor((({c}) * {size}) - vec2(0.5)) + vec2(1.0)) / {size});\n'
                        f'{ind}}}\n')
            old = m.group(0)[len(ind) + len('vec4 '):]
            code += (f'{ind}vec4 {name};\n{ind}if (g_dkPcf{r})\n{ind}{{\n{ind}    {name} = vec4({own}.{comp}, 0.0, 0.0, 0.0);\n'
                     f'{ind}}}\n{ind}else\n{ind}{{\n{ind}    {old}\n{ind}}}')
            edits.append((m.start(), m.end(), code))
    if not edits:
        return text
    for at, end, code in sorted(edits, reverse=True):
        text = text[:at] + code + text[end:]
    decl = ''.join(f'#ifndef SPIRV_CROSS_CONSTANT_ID_{_fc_id(r)}\n#define SPIRV_CROSS_CONSTANT_ID_{_fc_id(r)} 0u\n#endif\n'
                   f'const bool g_dkPcf{r} = (SPIRV_CROSS_CONSTANT_ID_{_fc_id(r)} & 49152u) == 49152u;\n' for r in sorted(used))
    return insert_globals(text, decl)


# ---------------------------------------------------------------------------------------------------------------------
# pass: onex — a draw at 1x (targets and every sampled texture): the texture scale codes and the pixel position's scale
# fold (sasrt-nx, 2026-11-08, the GPU round: sasrt_gpu_one_x, constant 926 bit 31)

ONEX_CODE_RE = re.compile(r'^(\s*uint (_\d+) = )(\(g_UboShared\.v\[\d+u\]\.[xyzw] >> 26u\) & 7u);$', re.M)


def pass_onex(text):
    """banjo-nx's scale1 and fragscale (left out of the default package since the internal resolutions) as a draw's
    choice: constant 926's bit 31 (render/draw.cpp SasrtPlainFetchMask: the draw's targets are 1x and the scale code of
    every texture word its pixel shader samples is 0; a pixel shader never samples fetch constant 31, so the bit is free)
    makes each texture word's scale code 0 (the seven-way select of the scale factor after it then folds to 1.0) and
    the pixel position's resolution scale (SharedConstants.resolution_scale) 1.0, which they are for that draw: the
    selects, the reciprocal and the multiplies go. Its default 0 leaves them as they were."""
    if 'SPIRV_CROSS_CONSTANT_ID_926' in text and 'g_sasrtOneX' in text:
        return text
    has_code = ONEX_CODE_RE.search(text) is not None
    span = main_span(text)
    has_scale = bool(span) and SCALE_WORD in text[span[0]:span[1]]
    if not has_code and not has_scale:
        return text
    text = ONEX_CODE_RE.sub(lambda m: f'{m.group(1)}g_sasrtOneX ? 0u : ({m.group(3)});', text)
    if has_scale:
        a, b = main_span(text)
        text = text[:a] + text[a:b].replace(SCALE_WORD, f'(g_sasrtOneX ? 1.0 : {SCALE_WORD})') + text[b:]
    onex = 'const bool g_sasrtOneX = (g_sasrtPlainFetch >> 31u) != 0u;\n'
    # vivapinata-nx (2026-11-12): in a vertex shader only with constant 975 too (bit 31 says the vertex shader's words
    # are at scale code 0 only since the shader round, render/draw.cpp SasrtPlainFetchMask's vs_entry; A/B 150)
    vertex = re.search(r'\bgl_Position\b', text) is not None
    if vertex:
        onex = 'const bool g_sasrtOneX = ((g_sasrtPlainFetch >> 31u) != 0u) && g_vivaRound;\n'
    anchor = 'const uint g_sasrtPlainFetch = SPIRV_CROSS_CONSTANT_ID_926;\n'
    if anchor in text:  # the plainfetch pass's declaration: after it
        text = text.replace(anchor, anchor + onex, 1)
    else:
        text = insert_globals(text, PLAINFETCH_DECL + onex)
    return with_viva_round(text) if vertex else text


# ---------------------------------------------------------------------------------------------------------------------
# pass: scalespec — each fetch's resolution scale code as a constant of the draw (ssasr-nx, 2026-11-30, the shader
# census: ssasr_gpu_fetch_scale_spec, A/B 307, constants 1350-1355)

_SS_CODE = re.compile(r'g_sasrtOneX \? 0u : \(\(g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 26u\) & 7u\)')


def pass_scalespec(text):
    """After onex, a texture word's scale code (bits 26-28) is read at run time whenever the draw is not at 1x
    (`g_sasrtOneX ? 0u : ((word >> 26u) & 7u)`), and a seven-way select turns it into a factor at every fetch: at 612
    and 837 lines, in every draw. Constant 1350 + 2 * d + r / 8 (d: 0 the 2D word v[r / 4], 1 the 3D word v[8 + r / 4],
    2 the cube word v[16 + r / 4]; fetch constant r < 16; render/draw.cpp SasrtSpecWordsOf [28]-[33]) holds 4 bits a
    fetch constant: bit 3 set when the draw's code is known, bits 0-2 the code. Each read takes the constant when known,
    so the select folds to one factor. Default 0: read as before. Same values: the same pixels. Pixel shaders only (the
    words come from the pixel shader's fetches)."""
    if 'g_ssasrScale' in text or 'g_sasrtOneX ? 0u : ((g_UboShared' not in text:
        return text
    used = set()

    def code(m):
        v = int(m.group(1))
        if v > 23:
            return m.group(0)
        d, base = (0, 0) if v < 8 else (1, 8) if v < 16 else (2, 16)
        r = (v - base) * 4 + 'xyzw'.index(m.group(2))
        if r >= 16:
            return m.group(0)
        w = 2 * d + r // 8
        used.add(w)
        sh = 4 * (r % 8)
        return (f'g_sasrtOneX ? 0u : ((((g_ssasrScale{w} >> {sh}u) & 8u) != 0u) ? ((g_ssasrScale{w} >> {sh}u) & 7u) : '
                f'((g_UboShared.v[{v}u].{m.group(2)} >> 26u) & 7u))')

    text = _SS_CODE.sub(code, text)
    if not used:
        return text
    decl = ''.join(f'#ifndef SPIRV_CROSS_CONSTANT_ID_{1350 + w}\n#define SPIRV_CROSS_CONSTANT_ID_{1350 + w} 0u\n'
                   f'#endif\nconst uint g_ssasrScale{w} = SPIRV_CROSS_CONSTANT_ID_{1350 + w};\n' for w in sorted(used))
    return insert_globals(text, decl)


# ---------------------------------------------------------------------------------------------------------------------
# pass: onexsize — a fetch's texel step at 1x without its float round trip (vivapinata-nx, 2026-11-12, the shader round)
# A fetch with a texel offset divides the offset by the texture's size at the draw's scale, written
# `vec2(uvec2(roundEven(vec2(uvec2(SIZE)) / vec2(CHAIN))))`, CHAIN the seven-way select of the scale factor on the texture
# word's scale code V. Where pass onex made V `g_sasrtOneX ? 0u : (...)`, the draws with constant 926's bit 31 have V = 0,
# so CHAIN is 1.0 (every arm compares V with a code of 1 or more; checked by evaluating it), x / 1.0 is x, x = float(u)
# is integral so roundEven(x) is x, and float(uint(float(u))) is float(u) for every u (float(u) is integral and at most
# 2^32, where the conversion back saturates to 2^32 - 1, whose float is 2^32 again). So the whole is vec2(uvec2(SIZE))
# in those draws: `(g_sasrtOneX ? vec2(uvec2(SIZE)) : <as it was>)`. Two conversions and a round a component (305 pixel
# shaders, 1,029 places). Without bit 31 the expression is as it was.

def _paren_end(t, i):
    """The index after the parenthesis that closes the one at t[i] == '(' (-1 if none)."""
    depth = 0
    for k in range(i, len(t)):
        c = t[k]
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth == 0:
                return k + 1
    return -1


def _top_args(t):
    """t's top-level comma-separated parts."""
    parts, depth, start = [], 0, 0
    for k, c in enumerate(t):
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
        elif c == ',' and depth == 0:
            parts.append(t[start:k].strip())
            start = k + 1
    parts.append(t[start:].strip())
    return parts


def _strip_parens(t):
    t = t.strip()
    while t.startswith('(') and _paren_end(t, 0) == len(t):
        t = t[1:-1].strip()
    return t


def _scale_chain_at_zero(t, var):
    """The value of a dk_sel chain on `var` when var is 0, as its text, or None if it is not such a chain."""
    t = _strip_parens(t)
    while t.startswith('dk_sel('):
        if _paren_end(t, 6) != len(t):
            return None
        args = _top_args(t[7:-1])
        if len(args) != 3:
            return None
        m = re.fullmatch(r'\((_\d+) == (\d+)u\)', args[0])
        if not m or m.group(1) != var or int(m.group(2)) == 0:
            return None
        t = _strip_parens(args[2])  # var == 0: the condition is false
    return t


# ---------------------------------------------------------------------------------------------------------------------
# pass: chaininline — a scale chain SPIRV-Cross put into a variable, back at its uses (port 2007; scconv-nx, 2026-12-26)

_CI_DEF = re.compile(r'^[ \t]*vec2 (_\d+) = vec2\((dk_sel\(.*\))\);\n', re.M)


def pass_chaininline(text):
    """SPIRV-Cross names an expression used more than once: a shader with several taps of one texture (four neighbours of
    a depth map, a blur) has `vec2 _N = vec2(CHAIN);`, CHAIN the select on the texture word's scale code, and
    `roundEven(vec2(SIZE) / _N)` in every size. onexsize, sizert, scaledsize and rcptab look for `/ vec2(CHAIN)` and left
    all of them: Splinter Cell: Conviction's dearest pixel shader ran the chain and the size's round trip at every pixel.
    CHAIN's text in place of the name is the same expression: every name in it is written once, before. Only in those
    round trips; the variable goes when nothing else reads it. Pixel shaders only."""
    if 'g_sasrtOneX' not in text or 'roundEven(vec2(' not in text:
        return text
    for name, chain in [(m.group(1), m.group(2)) for m in _CI_DEF.finditer(text)]:
        mv = re.search(r'\((_\d+) == \d+u\)', chain)
        if not mv or _scale_chain_at_zero(chain, mv.group(1)) != '1.0':
            continue
        written = [n for n in {name, *re.findall(r'\b_\d+\b', chain)}
                   if len(re.findall(r'\b' + n + r'\b(?:\.\w+|\[[^\]]*\])*\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)', text)) != 1]
        if written:
            continue
        at = re.search(r'^[ \t]*vec2 ' + name + r' = vec2\(.*\n', text, re.M)
        out, i = [text[:at.end()]], at.end()
        for m in re.finditer(r'roundEven\(vec2\(', text[at.end():]):
            j = at.end() + m.start()
            x_end = _paren_end(text, j + len('roundEven(vec2'))
            if j < i or x_end < 0 or not text.startswith(f' / {name})', x_end):
                continue
            out.append(text[i:x_end] + f' / vec2({chain}))')
            i = x_end + len(f' / {name})')
        text = ''.join(out) + text[i:]
        if len(re.findall(r'\b' + name + r'\b', text)) == 1:
            text = text[:at.start()] + text[at.end():]
    return text


_OS_HEAD = 'vec2(uvec2(roundEven(vec2(uvec2('


def pass_onexsize(text):
    if 'g_sasrtOneX' not in text or _OS_HEAD not in text:
        return text
    out, i, done = [], 0, 0
    while True:
        j = text.find(_OS_HEAD, i)
        if j < 0:
            out.append(text[i:])
            break
        end = _paren_end(text, j + 4)  # the outer vec2(...)
        inner = j + len('vec2(uvec2(roundEven(')
        size_end = _paren_end(text, inner + 4)  # vec2(uvec2(SIZE))
        ok = end > 0 and size_end > 0
        if ok:
            size = text[inner:size_end]
            rest = text[size_end:end]
            m = re.match(r' / vec2\(', rest)
            ok = bool(m) and rest.endswith(')))')
        if ok:
            div_open = size_end + len(' / vec2')
            div_end = _paren_end(text, div_open)
            ok = div_end == end - 3  # `... / vec2(CHAIN)` then the roundEven's, uvec2's and vec2's closing
        if ok:
            chain = text[div_open + 1:div_end - 1]
            mv = re.search(r'\((_\d+) == \d+u\)', chain)
            ok = bool(mv) and _scale_chain_at_zero(chain, mv.group(1)) == '1.0' and re.search(
                r'\buint ' + re.escape(mv.group(1)) + r' = g_sasrtOneX \? 0u : ', text) is not None
        if not ok:
            out.append(text[i:j + len(_OS_HEAD)])
            i = j + len(_OS_HEAD)
            continue
        out.append(text[i:j] + f'((g_sasrtOneX && g_vivaRound) ? {size} : {text[j:end]})')  # 975: A/B 150
        i = end
        done += 1
    return with_viva_round(''.join(out)) if done else text


# ---------------------------------------------------------------------------------------------------------------------
# pass: sizert — a fetch's texel step without its float round trip wherever its scale code is known 0 (ssasr-nx,
# 2026-11-30, the shader census: A/B 312, constant 1360 bit 0)
# onexsize drops the round trip of `vec2(uvec2(roundEven(vec2(uvec2(SIZE)) / vec2(CHAIN))))` at 1x, but the translator
# writes most texel steps from a uvec3 size: `vec2(uvec2(roundEven(vec2(_N.xy) / vec2(CHAIN))))` (2D, stacked) and
# `vec3(uvec3(uvec2(roundEven(vec2(_N.xy) / vec2(CHAIN))), Z))` (3D): 130,000 places in the pixel shaders, which the
# race's 1x variants still run (two float-to-integer and two integer-to-float conversions and a round a slot). With the
# code V known 0 (constant 926 bit 31, g_sasrtOneX; or pass scalespec's word saying the draw's code is 0) CHAIN is 1.0,
# and as onexsize argues float(uint(roundEven(float(u) / 1.0))) is float(u) for every u, so each form is the float of
# its unsigned size: `(K ? vec2(X) : <as it was>)`, K a constant (folded either way). Only where the uvec2 goes straight
# into a float conversion (the two forms) and X is unsigned. Constant 1360 (0 by default): bit 0 set keeps the round trip
# (the A/B's off half). Pixel shaders only.
SIZERT_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1360\n#define SPIRV_CROSS_CONSTANT_ID_1360 0u\n#endif\n'
               'const uint g_ssasrOff = SPIRV_CROSS_CONSTANT_ID_1360;\n')
_SR_HEAD = 'uvec2(roundEven(vec2('
_SR_KNOWN = re.compile(r'\(\(\(\(g_ssasrScale(\d) >> (\d+)u\) & 8u\) != 0u\) \?')


def pass_sizert(text):
    """The texel step's size round trip (uvec2 of roundEven of float size / factor) as the float size where the draw's
    scale code is known 0 (1x, or scalespec's word); constant 1360 bit 0 keeps it."""
    if 'g_ssasrOff' in text or 'g_sasrtOneX' not in text or _SR_HEAD not in text:
        return text
    vdefs = {m.group(1): m.group(2) for m in re.finditer(r'\buint (_\d+) = g_sasrtOneX \? 0u : (.*);$', text, re.M)}
    if not vdefs:
        return text
    unsigned = set(re.findall(r'\buvec[234] (_\d+)\b', text))
    out, i, done = [], 0, 0
    while True:
        j = text.find(_SR_HEAD, i)
        if j < 0:
            out.append(text[i:])
            break
        u_end = _paren_end(text, j + 5)  # the uvec2(...)
        x_open = j + len('uvec2(roundEven(vec2')
        x_end = _paren_end(text, x_open)  # vec2(X)
        ok = u_end > 0 and x_end > 0
        if ok:
            x = text[x_open + 1:x_end - 1]
            mx = re.fullmatch(r'(_\d+)\.xy', x)
            ok = (bool(mx) and mx.group(1) in unsigned) or (x.startswith('uvec2(') and _paren_end(x, 5) == len(x))
        if ok:
            ok = text.startswith(' / vec2(', x_end)
        if ok:
            div_open = x_end + len(' / vec2')
            div_end = _paren_end(text, div_open)
            ok = div_end == u_end - 2  # `/ vec2(CHAIN)` then roundEven's and uvec2's closing
        if ok:
            chain = text[div_open + 1:div_end - 1]
            mv = re.search(r'\((_\d+) == \d+u\)', chain)
            ok = bool(mv) and mv.group(1) in vdefs and _scale_chain_at_zero(chain, mv.group(1)) == '1.0'
        start = end = -1
        if ok:
            known = _SR_KNOWN.match(vdefs[mv.group(1)])
            k = '((g_ssasrOff & 1u) == 0u) && ' + (
                f'(g_sasrtOneX || ((g_ssasrScale{known.group(1)} >> {known.group(2)}u) & 15u) == 8u)' if known
                else 'g_sasrtOneX')
            if text[j - 5:j] == 'vec2(' and (text.startswith(')', u_end) or text.startswith('.xy)', u_end)):
                # vec2(uvec2(...)) or vec2(uvec2(...).xy)
                start, end = j - 5, (u_end + 1 if text.startswith(')', u_end) else u_end + 4)
                repl = f'(({k}) ? vec2({x}) : {text[start:end]})'
            elif text[j - 11:j] == 'vec3(uvec3(' and text.startswith(', ', u_end):  # vec3(uvec3(uvec2(...), Z))
                start = j - 11
                end = _paren_end(text, start + 4)
                uv3_end = _paren_end(text, start + 10)
                z = text[u_end + 2:uv3_end - 1]
                if end == uv3_end + 1 and _top_args(z) == [z.strip()]:
                    repl = f'(({k}) ? vec3(uvec3({x}, {z})) : {text[start:end]})'
                else:
                    start = -1
        if start < 0:
            out.append(text[i:j + len(_SR_HEAD)])
            i = j + len(_SR_HEAD)
            continue
        out.append(text[i:start] + repl)
        i = end
        done += 1
    if not done:
        return text
    return insert_globals(''.join(out), SIZERT_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: porigin — the pixel origin known (0, 0) (ssasr-nx, 2026-11-30, the shader census: A/B 313, constant 1378)
# The translator's pixel position (the Xenos VPOS input: 1,905 of SSASR's pixel shaders) subtracts the draw's pixel
# origin (SharedConstants.pixel_origin, v[84].xy: a draw predicated to one tile has the tile's corner), which is (0, 0)
# for every other draw. Constant 1378 = 1 says so (render/draw.cpp SasrtSpecWordsOf; its own constant, so the shaders
# that do not read the origin keep their variants): x - 0.0 is x for every x (-0.0 and NaN too), so the two
# subtractions go. 0 (the default): read as before. Pixel shaders only.
PORIGIN_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1378\n#define SPIRV_CROSS_CONSTANT_ID_1378 0u\n#endif\n'
                'const uint g_ssasrOrigin0 = SPIRV_CROSS_CONSTANT_ID_1378;\n')


def pass_porigin(text):
    """The pixel origin's two words as 0.0 where constant 1378 says the draw's are; read at run time otherwise."""
    words = ('uintBitsToFloat(g_UboShared.v[84u].x)', 'uintBitsToFloat(g_UboShared.v[84u].y)')
    span = main_span(text)
    if not span or 'g_ssasrOrigin0' in text:
        return text
    a, b = span
    body = text[a:b]
    if not any(w in body for w in words):
        return text
    for w in words:
        body = body.replace(w, f'((g_ssasrOrigin0 != 0u) ? 0.0 : {w})')
    return insert_globals(text[:a] + body + text[b:], PORIGIN_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: noearly — Renut's early alpha test made optional, constant 976 (vivapinata-nx, 2026-11-12, the shader round;
# A/B 151, render/draw.cpp vivapinata_shader_noearly)
# The translator's early alpha test (tools/renut_early_alpha.py) computes the alpha ahead of the main body and discards a
# quad whose four pixels all fail the alpha test by a margin; the main body's own test then discards each failing pixel.
# It pays where whole quads fail often and the main body after it is long. After the shader round the grass shell's main
# body is short: the test is 19 of its 80 instructions, run by every fragment, and saves about 40 for a quad it kills.
# Constant 976 = 0 skips the block: every quad it would have killed is killed by the main body's test (each of its
# pixels fails that test: the block fails a pixel only when it fails by the margin), and the block writes nothing the
# rest reads (checked here: no assignment inside it to a name declared outside it), so the same pixels. Default 1: as
# before. Which shaders gain is the console's answer (the A/B's items).
NOEARLY_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_976\n#define SPIRV_CROSS_CONSTANT_ID_976 1u\n#endif\n'
                'const bool g_vivaEarly = SPIRV_CROSS_CONSTANT_ID_976 != 0u;\n')


def _noearly_keep():
    """tools/noearly_keep.txt: the pixel shaders that keep the early test (the console's A/B 91, now 151, found them
    slower without)."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'noearly_keep.txt')
    if not os.path.isfile(path):
        return set()
    return {l.split('#')[0].strip().upper() for l in open(path, encoding='utf-8') if l.split('#')[0].strip()}


NOEARLY_KEEP = _noearly_keep()


def pass_noearly(text, name=None):
    if 'SPIRV_CROSS_CONSTANT_ID_976' in text:
        return text
    if name and name.upper().replace('PS_', '').replace('.GLSL', '') in NOEARLY_KEEP:
        return text
    found = list(EARLY_IF_RE.finditer(text))
    if len(found) != 1:
        return text
    m = found[0]
    open_i = text.index('{', m.end() - 1)
    close_i = matching(text, open_i, '{', '}')
    if close_i < 0:
        return text
    block = text[open_i:close_i + 1]
    declared = set(re.findall(r'\b(?:float|int|uint|bool|[iub]?vec[234]|mat[234])\s+(_\d+)\b', block))
    for name in re.findall(r'(?<![\w.])(_\d+)(?:\.[xyzw]+)?\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)', block):
        if name not in declared:
            return text  # the block assigns something outside it: skipping it would change what follows
    cond_at = text.index('if (DK_ALPHA_FUNC != 7u)', m.start())
    text = text[:cond_at] + 'if (DK_ALPHA_FUNC != 7u && g_vivaEarly)' + text[cond_at + len('if (DK_ALPHA_FUNC != 7u)'):]
    return insert_globals(text, NOEARLY_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: earlykill — the final alpha test moved up to right after what it needs (vivapinata-nx, 2026-11-12, the shader
# round; constant 977, A/B 152, render/draw.cpp vivapinata_shader_earlykill)
# Renut's pixel shaders test alpha as their last statement, after all their colour arithmetic. A pixel the test discards
# still runs that arithmetic, and a warp whose pixels all fail runs it for nothing. With 977 = 1 the top-level
# statements of main before the test are split in two: those the test needs (its operands, transitively), those that
# fetch a texture, take a derivative, discard or write an output (they must run for every pixel the quad still has), and
# those a staying statement reads, overwrites or writes after them, stay before it; the others (pure arithmetic only
# the colour uses) move after it in their order. Moving pure statements past a discard changes nothing for the pixels
# that survive it (the same operations on the same values, no derivative after the discard) and the test sees the
# same values, so the same pixels. 977 = 0 (default): the test where it was, the statements in the new order (the same
# values). The grass shell: its alpha kill at instruction 48 of 61 instead of 60; 98381523: 46 of 71 instead of 70.
EARLYKILL_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_977\n#define SPIRV_CROSS_CONSTANT_ID_977 0u\n#endif\n'
                  'const bool g_vivaKill = SPIRV_CROSS_CONSTANT_ID_977 != 0u;\n')
_EK_TEST = re.compile(r'\n    float (_\d+) = uintBitsToFloat\(g_UboShared\.v\[34u\]\.z\);\n'
                      r'    if \((!\(\(g_banjoAlphaFunc != 0u\) \? .*? : dk_alpha_pass\(g_UboShared\.v\[34u\]\.w, '
                      r'(_\d+(?:\.[xyzw])?), \1\)\))\)\n    \{\n        discard;\n    \}\n')
_EK_NAME = r'(?<![\w.])(_\d+)\b'
_EK_WRITE = re.compile(r'(?<![\w.])(_\d+)(?:\.[xyzw]+|\[[^\]]*\])?\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)')
_EK_DECL = re.compile(r'\b(?:float|int|uint|bool|[iub]?vec[234]|mat[234])\s+(_\d+)\b')
_EK_INCR = re.compile(r'(?:\+\+|--)\s*(_\d+)|(_\d+)\s*(?:\+\+|--)')
_EK_BARRIER = re.compile(r'\b(texture\w*|texelFetch\w*|textureSize|dFd\w+|fwidth\w*|interpolateAt\w+|image\w+|atomic\w+|'
                         r'barrier|discard|return|out_var_\w+|gl_FragDepth|gl_SampleMask)\b')


def _ek_units(body):
    """main's top-level statements, each a list of lines; a compound statement (an if / else chain, a do-while, a
    for, a block) with the attribute and comment lines before it is one."""
    lines = body.split('\n')
    units, cur, depth, i = [], [], 0, 0
    while i < len(lines):
        line = lines[i]
        s = line.strip()
        cur.append(line)
        depth += line.count('{') - line.count('}')
        i += 1
        if depth > 0:
            continue
        if not s or s.startswith('//') or s.startswith('SPIRV_CROSS_') or s.startswith('#'):
            if s.startswith('#'):
                units.append(cur)
                cur = []
            continue
        if s.endswith('{') or re.match(r'^(if|for|while|do|switch)\b', s) or s == 'else':
            if s.endswith(';'):
                units.append(cur)
                cur = []
            continue
        if s == '}' or s.startswith('} '):
            j = i
            while j < len(lines) and not lines[j].strip():
                j += 1
            if j < len(lines) and re.match(r'^else\b', lines[j].strip()):
                continue
            units.append(cur)
            cur = []
            continue
        if s.endswith(';'):
            units.append(cur)
            cur = []
    if cur:
        units.append(cur)
    return units


def pass_earlykill(text):
    if 'SPIRV_CROSS_CONSTANT_ID_977' in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    found = list(_EK_TEST.finditer(body))
    if len(found) != 1:
        return text
    m = found[0]
    before, test, after = body[:m.start() + 1], body[m.start() + 1:m.end()], body[m.end():]
    units = _ek_units(before.rstrip('\n'))
    if sum(len(u) for u in units) != len(before.rstrip('\n').split('\n')):
        return text  # the split lost or doubled a line: leave the shader as it is
    info = []
    for u in units:
        ut = '\n'.join(u)
        w = set(_EK_WRITE.findall(ut)) | set(_EK_DECL.findall(ut)) | {x or y for x, y in _EK_INCR.findall(ut)}
        info.append((w, set(re.findall(_EK_NAME, ut)), bool(_EK_BARRIER.search(ut)) or ut.lstrip().startswith('#')))
    n = len(units)
    need = set(re.findall(_EK_NAME, m.group(2)))
    stay = [inf[2] for inf in info]
    changed = True
    while changed:
        changed = False
        for k in range(n - 1, -1, -1):
            if stay[k]:
                continue
            w, r, _ = info[k]
            if w & need:
                stay[k] = changed = True
                continue
            for j in range(k + 1, n):
                if stay[j]:
                    wj, rj, _ = info[j]
                    if (w & rj) or (wj & r) or (wj & w):
                        stay[k] = changed = True
                        break
    moved = [k for k in range(n) if not stay[k]]
    if not moved:
        return text
    test_lines = test.rstrip('\n').split('\n')
    gated = ['        ' + l[4:] if l.startswith('    ') else l for l in test_lines[1:]]
    out = [l for k in range(n) if stay[k] for l in units[k]]
    out += [test_lines[0], '    if (g_vivaKill)', '    {'] + gated + ['    }']
    out += [l for k in moved for l in units[k]]
    out += ['    if (!g_vivaKill)', '    {'] + gated + ['    }']
    text = text[:a] + '\n'.join(out) + '\n' + after + text[b:]
    return insert_globals(text, EARLYKILL_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: facesign — the Xenos face register's sign test without its reciprocal (sasrt-nx, 2026-11-08, the GPU round:
# sasrt_gpu_face_sign, constant 928, 1 by default)

FACESIGN_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_928\n#define SPIRV_CROSS_CONSTANT_ID_928 1u\n#endif\n'
                 'const uint g_sasrtFaceSign = SPIRV_CROSS_CONSTANT_ID_928;\n')
_FS_TAIL = re.compile(r'\.x, (_\d+), (_\d+)\) >= 0\.0')
FLT_MAX_WORD = 'uintBitsToFloat(g_UboShared.v[83u].w)'


def pass_facesign(text):
    """Renut's shaders give the Xenos face register's sign as `clamp(1.0 / Y, -FLT_MAX, FLT_MAX) >= 0.0`, Y the pixel
    position (gl_FragCoord / the resolution scale, less half a pixel and the tile origin) times +1 or -1 by
    gl_FrontFacing: a reciprocal (a quarter-rate MUFU on Maxwell), two clamps and a compare a pixel, for one sign. For
    any Y that is not NaN the answer is Y's sign bit clear (1 / +0 is +inf, 1 / -0 is -inf, and the clamp keeps the
    sign); Y is never NaN (the position, the scale and the origin are finite, the scale above 0). Constant 928 (1 by
    default; 0 when sasrt_gpu_face_sign is off, render/pipeline.cpp) picks the sign bit; 0 the expression as it was."""
    if 'gl_FrontFacing' not in text or 'clamp(1.0 / (' not in text or 'SPIRV_CROSS_CONSTANT_ID_928' in text:
        return text
    hi_vars = set(re.findall(r'float (_\d+) = ' + re.escape(FLT_MAX_WORD) + ';', text))
    lo_vars = {lo: hi for lo, hi in re.findall(r'float (_\d+) = -(_\d+);', text) if hi in hi_vars}
    out, i, changed = [], 0, False
    key = 'clamp(1.0 / ('
    while True:
        j = text.find(key, i)
        if j < 0:
            break
        open_idx = j + len('clamp(1.0 / ')
        close = matching(text, open_idx, '(', ')')
        m = _FS_TAIL.match(text, close + 1) if close > 0 else None
        expr = text[open_idx:close + 1] if close > 0 else ''
        if (m and 'gl_FrontFacing' in expr and 'gl_FragCoord' in expr and lo_vars.get(m.group(1)) == m.group(2)):
            lo, hi = m.group(1), m.group(2)
            out.append(text[i:j])
            out.append(f'((g_sasrtFaceSign != 0u) ? ((floatBitsToUint({expr}.x) >> 31u) == 0u) : '
                       f'(clamp(1.0 / {expr}.x, {lo}, {hi}) >= 0.0))')
            i = m.end()
            changed = True
        else:
            out.append(text[i:j + 1])
            i = j + 1
    if not changed:
        return text
    out.append(text[i:])
    return insert_globals(''.join(out), FACESIGN_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: gpr32 — the listed shaders get constant 910: compiled with 32 GPRs at most when it is 1

GPR32_LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gpr32_shaders.txt')
GPR32_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_910\n#define SPIRV_CROSS_CONSTANT_ID_910 0u\n#endif\n'
              'const uint g_banjoGpr32 = SPIRV_CROSS_CONSTANT_ID_910;\n')
_GPR32 = None


def pass_gpr32(text, name=None):
    """On Maxwell a warp's registers come in blocks of 8 per thread: 33-40 GPRs leave about 48 of the SM's 64 warp
    slots, 32 all of them, to hide texture latency with. The pixel shaders tools/gpr32_shaders.txt lists (33-40 GPRs:
    the fur family, the top of the console's GPU profile) declare constant 910; with 910 = 1 (banjo_deko3d_gpr32,
    off by default: whether the spills cost less than the occupancy gives is for the console to measure) uam
    compiles them with a 32-GPR register file (compiler_iface.cpp CompileBest: the define's text), spilling the rest
    (the fur shader: 15 loads, 5 stores). The constant changes no code by itself."""
    global _GPR32
    if _GPR32 is None:
        _GPR32 = set()
        if os.path.isfile(GPR32_LIST):
            for line in open(GPR32_LIST, encoding='utf-8'):
                line = line.strip()
                if line and not line.startswith('#'):
                    _GPR32.add(line.upper())
    if name is None or name.upper() not in _GPR32 or 'SPIRV_CROSS_CONSTANT_ID_910' in text:
        return text
    return insert_before_main(text, GPR32_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: mingprs — the listed pixel shaders keep fewer warps in flight

MIN_GPRS_LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'min_gprs_shaders.txt')
_MIN_GPRS = None


def min_gprs_list(path=None):
    """{hash: registers} of tools/min_gprs_shaders.txt: a hash and a count from 1 to 255 a line; another line stops the
    build (a list that says nothing would look like a measurement without an effect)."""
    out = {}
    path = path or MIN_GPRS_LIST
    if os.path.isfile(path):
        for number, line in enumerate(open(path, encoding='utf-8'), 1):
            line = line.split('#')[0].split()
            if not line:
                continue
            if len(line) != 2 or not re.fullmatch('[0-9A-Fa-f]{16}', line[0]) or not line[1].isdigit() or \
                    not 1 <= int(line[1]) <= 255:
                raise ValueError(f'{path}:{number}: a shader hash and 1 to 255 registers wanted')
            out[line[0].upper()] = int(line[1])
    return out


def pass_mingprs(text, name=None):
    """Port 1206 (fh1-nx, KazekiKitten, 2026-12-26): the other way round from gpr32. More warps in flight hide latency, but a
    pass that reads many texels a pixel also reads more places at once, and the warps push each other's lines out of the
    texture cache: on fh1-nx's console a 16-fetch pass over 1280x720 (GPU 307 MHz) took 3.20 ms with the 15 registers it
    needs, 1.83 with 64, 1.60 with 96 and 128. A pixel shader tools/min_gprs_shaders.txt names gets '#define DK_MIN_GPRS N':
    uam raises the count in its program header (compiler_iface.cpp RaiseGprs) and changes nothing else, so every pixel is the
    same. The list is empty: which pass gains is for a game's console measurement to say. Only a named shader's text
    changes, and with it its entry in the DKSH cache."""
    global _MIN_GPRS
    if _MIN_GPRS is None:
        _MIN_GPRS = min_gprs_list()
    floor = _MIN_GPRS.get(name.upper()) if name else None
    if not floor or 'DK_MIN_GPRS' in text:
        return text
    return insert_before_main(text, f'#define DK_MIN_GPRS {floor}\n')


# ---------------------------------------------------------------------------------------------------------------------
# pass: bonesel — a predicated bone's data select under its own accumulate select (2026-10-20)

BONESEL_NAMED_RE = re.compile(r'mix\((_\d+), \((_\d+) \* ([\w.]+)\) \+ \1, (_\d+)\)')


def pass_bonesel(text):
    """Skinning with predicated bones (pred-select): bone k's rows are `D = mix(P, L, c)` (the fetch L when the bone's
    weight is not zero, else the register's old value P) and its sum `mix(A, (D * w) + A, c)`. Under the same c the
    sum keeps A whenever D would be P, so the sum reads L itself: `mix(A, (L * w) + A, c)` (the same multiply-add of
    the same values when c holds). D stays defined for any other reader; with none left (the next bone's data select
    goes the same way) the compiler drops it: a select per component less (36 a vertex for 3 predicated bones). Both
    forms: D a variable (`vec4 D = mix(P, L, c);`, then `vec4 D_bl = L;` ahead of it) and the data select written
    inside the sum."""
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    count = 0
    # Named: D defined by a select on the sum's own condition.
    defs = {}
    for m in re.finditer(r'^([ \t]*)vec4 (_\d+) = mix\((.*)\);$', body, re.M):
        args = _split_args(m.group(3))
        if len(args) == 3 and re.fullmatch(r'_\d+', args[2].strip()) and re.fullmatch(r'_\d+', args[0].strip()):
            defs[m.group(2)] = (m, args[1].strip(), args[2].strip())
    renamed = {}

    def named(mm):
        nonlocal count
        acc, d, w, c = mm.groups()
        info = defs.get(d)
        if not info or info[2] != c:
            return mm.group(0)
        renamed[d] = info
        count += 1
        return f'mix({acc}, ({d}_bl * {w}) + {acc}, {c})'
    body = BONESEL_NAMED_RE.sub(named, body)
    for d, (m, load, c) in renamed.items():
        line = re.compile(r'^([ \t]*)vec4 ' + d + r' = mix\(', re.M).search(body)
        if not line:
            return text
        body = body[:line.start()] + f'{line.group(1)}vec4 {d}_bl = {load};\n' + body[line.start():]
        # the data select itself reads D_bl (one load, as before)
        body = body.replace(f'vec4 {d} = mix({m.group(3)});', f'vec4 {d} = mix({_split_args(m.group(3))[0].strip()}, '
                            f'{d}_bl, {c});', 1)
    # Inline: mix(A, (mix(P, L, c) * w) + A, c).
    out, pos = [], 0
    for mm in re.finditer(r'mix\((_\d+), \(mix\(', body):
        if mm.start() < pos:
            continue
        acc = mm.group(1)
        inner_open = mm.end() - 1
        inner_close = matching(body, inner_open, '(', ')')
        if inner_close < 0:
            continue
        iargs = _split_args(body[inner_open + 1:inner_close])
        if len(iargs) != 3:
            continue
        c = iargs[2].strip()
        tail = re.match(r' \* ([\w.]+)\) \+ ' + re.escape(acc) + r', ' + re.escape(c) + r'\)', body[inner_close + 1:])
        if not re.fullmatch(r'_\d+', c) or not tail:
            continue
        out.append(body[pos:mm.start()])
        out.append(f'mix({acc}, ({iargs[1].strip()} * {tail.group(1)}) + {acc}, {c})')
        pos = inner_close + 1 + tail.end()
        count += 1
    if pos:
        out.append(body[pos:])
        body = ''.join(out)
    if not count:
        return text
    return text[:a] + body + text[b:]


# ---------------------------------------------------------------------------------------------------------------------
# pass: deadcomp — a constructor's component overwritten before anything reads it (2026-10-20)

_DC_CTOR = re.compile(r'^([ \t]*)vec([234]) (_\d+) = vec\2\((.*)\);$')


def pass_deadcomp(text):
    """`vec4 x = vec4(a, b, c, d);` then, in the same block before any read of x, `x.w = e;`: the constructor's d is
    never read, so it is 0.0 (a value the next light's vector carries from the light before goes, which guardsel then
    sees). Only plain single-component writes at the same level whose right side does not mention x count; any other
    occurrence of x, a deeper or shallower line, ends the search."""
    span = main_span(text)
    if not span:
        return text
    a, b = span
    lines = text[a:b].split('\n')
    count = 0
    for i, ln in enumerate(lines):
        m = _DC_CTOR.match(ln)
        if not m:
            continue
        ind, n, x = m.group(1), int(m.group(2)), m.group(3)
        args = _split_args(m.group(4))
        if len(args) != n:
            continue
        name_re = re.compile(r'(?<![\w.])' + re.escape(x) + r'\b')
        dead = set()
        for j in range(i + 1, len(lines)):
            lj = lines[j]
            if not lj.strip():
                continue
            if not lj.startswith(ind) or lj[len(ind):len(ind) + 1] in (' ', '\t') or lj.strip() in ('{', '}'):
                break
            w = re.match(r'^[ \t]*' + re.escape(x) + r'\.([xyzw]) = (.*);$', lj)
            if w and not name_re.search(w.group(2)):
                c = 'xyzw'.index(w.group(1))
                if c < n:
                    dead.add(c)
                continue
            if name_re.search(lj):
                break
        dead = {c for c in dead if args[c].strip() != '0.0'}
        if not dead:
            continue
        for c in dead:
            args[c] = ' 0.0' if c else '0.0'
        lines[i] = f'{ind}vec{n} {x} = vec{n}({",".join(args)});'
        count += len(dead)
    if not count:
        return text
    return text[:a] + '\n'.join(lines) + text[b:]


# ---------------------------------------------------------------------------------------------------------------------
# pass: guardsel — a select whose other arm nobody reads (2026-10-20)

_GS_VAR = re.compile(r'(?<![\w.])(_\d+)\b')
_GS_TYPES = r'(?:[biu]?vec[234]|float|int|uint|bool)'
_GS_ASSIGN = re.compile(r'^([ \t]*)(?:' + _GS_TYPES + r' )?(_\d+)((?:\.[xyzw]+)?) = (.*);$')
_GS_DECL = re.compile(r'^\s*' + _GS_TYPES + r' _\d+;$')


def _gs_selects(expr, booleans):
    """(condition, true arm span, false arm span, call span) of each select in expr: dk_sel(c, a, b), and mix(b, a, s)
    where s is bvecN(x) or a bool / bvec variable (a mix by a float is a blend, never taken)."""
    out = []
    for m in re.finditer(r'(?<![\w.])(dk_sel|mix)\(', expr):
        op = m.end() - 1
        cl = matching(expr, op, '(', ')')
        if cl < 0:
            continue
        args = _split_args(expr[op + 1:cl])
        if len(args) != 3:
            continue
        spans, pos = [], op + 1
        for x in args:
            spans.append((pos, pos + len(x)))
            pos += len(x) + 1
        if m.group(1) == 'dk_sel':
            out.append((args[0], spans[1], spans[2], (m.start(), cl + 1)))
            continue
        sel = args[2].strip()
        mm = re.fullmatch(r'bvec[234]\((_\d+|true|false)\)', sel)
        if mm and (mm.group(1) in booleans or mm.group(1) in ('true', 'false')):
            out.append((mm.group(1), spans[1], spans[0], (m.start(), cl + 1)))
        elif sel in booleans:
            out.append((sel, spans[1], spans[0], (m.start(), cl + 1)))
    return out


def _gs_analyse(text):
    """pass_guardsel's analysis (also pass_lightbranch's): None, or the main body's lines and what is known
    about them (see pass_guardsel)."""
    span = main_span(text)
    if not span:
        return None
    a, b = span
    body = text[a:b]
    if re.search(r'\b(for|while|do)\b', body):
        return None
    lines = body.split('\n')
    booleans = set(re.findall(r'\b(?:bool|bvec[234]) (_\d+)\b', text))
    assigns = {}
    for i, ln in enumerate(lines):
        m = _GS_ASSIGN.match(ln)
        if m:
            assigns.setdefault(m.group(2), []).append(i)
    alias = {}
    for v, idx in assigns.items():
        if len(idx) == 1:
            m = (re.match(r'^\s*bvec[234] ' + v + r' = bvec[234]\((_\d+|true|false)\);$', lines[idx[0]]) or
                 re.match(r'^\s*bool ' + v + r' = (_\d+)(?: && \1)?;$', lines[idx[0]]))
            if m:
                alias[v] = m.group(1)

    def norm(c):
        c = _unparen(c)
        while c in alias:
            c = alias[c]
        return c

    def block_close(k):  # the line of the } closing the { at line k
        d = 0
        for e in range(k, len(lines)):
            s2 = lines[e].strip()
            if s2 == '{':
                d += 1
            elif s2 == '}':
                d -= 1
                if d == 0:
                    return e
        return -1

    def block_of(i):  # (open, close) of the innermost block holding line i
        depth = 0
        for k in range(i - 1, -1, -1):
            s2 = lines[k].strip()
            if s2 == '}':
                depth += 1
            elif s2 == '{':
                if depth == 0:
                    return k, block_close(k)
                depth -= 1
        return None

    def exclusive(i, j):  # line i in an if's then-block, line j in its else-block
        blk = block_of(i)
        if not blk or blk[0] < 1 or not lines[blk[0] - 1].strip().startswith('if ('):
            return False
        k = blk[1] + 1
        if k + 1 >= len(lines) or lines[k].strip() != 'else' or lines[k + 1].strip() != '{':
            return False
        return k + 1 < j < block_close(k + 1)

    single_cache = {}

    def single(c):
        if re.fullmatch(r'_\d+', c) is None:
            return False
        if c not in single_cache:
            idx = assigns.get(c, [])
            single_cache[c] = len(idx) == 1 or (len(idx) == 2 and exclusive(idx[0], idx[1]))
        return single_cache[c]

    # a float that is a condition's 0 / 1 (the bool01 pass's float(c) and float(!c))
    as_float = {}
    for v, idx in assigns.items():
        if len(idx) == 1:
            m = re.match(r'^\s*float ' + v + r' = float\((!?)\(?(_\d+)\)?\);$', lines[idx[0]])
            if m:
                as_float[v] = (m.group(2), not m.group(1))

    def if_guard(cond_line):  # the guard of an `if (c)` / `if (!c)` / `if (!(c))` / `if (f == 0.0)` line's block
        m = re.fullmatch(r'\s*if \((!?)\(?(_\d+)\)?\)', cond_line)
        if m:
            c = norm(m.group(2))
            return (c, not m.group(1)) if single(c) else None
        m = re.fullmatch(r'\s*if \((_\d+) == ([01])\.0\)', cond_line)
        if m and m.group(1) in as_float:
            c, pol = as_float[m.group(1)]
            c = norm(c)
            return (c, pol == (m.group(2) == '1')) if single(c) else None
        return None

    # the if / else blocks around each line (guards of the block conditions)
    block_guards = []
    stack, last_closed = [], None
    for i, ln in enumerate(lines):
        s = ln.strip()
        if s == '{':
            prev = lines[i - 1].strip() if i else ''
            if prev.startswith('if ('):
                stack.append(if_guard(lines[i - 1]))
            elif prev == 'else' and last_closed is not None:
                stack.append((last_closed[0], not last_closed[1]))
            else:
                stack.append(None)
            last_closed = None
        elif s == '}':
            last_closed = stack.pop() if stack else None
        elif s != 'else':
            last_closed = None
        block_guards.append(frozenset(g for g in stack if g is not None))

    # implications between conditions: (x, true) => (a, true) for x = a && b; (x, p) => (a, !p) for x = !a; a
    # condition assigned once in each arm of an if / else implies what both arms imply (an arm assigning false, or
    # true for the false side, implies everything: it never gives that value)
    imp = {}

    def add_imp(k, g):
        imp.setdefault(k, set()).add(g)
    every = object()
    two_arm = {}
    for v, idx in assigns.items():
        if not single(v):
            continue
        if len(idx) == 1:
            m = re.match(r'^\s*bool ' + v + r' = (.+);$', lines[idx[0]])
            if not m:
                continue
            e = _unparen(m.group(1))
            parts = [_unparen(x) for x in e.split(' && ')] if ' && ' in e and ' || ' not in e else None
            if parts and all(re.fullmatch(r'_\d+', x) for x in parts):
                for x in parts:
                    x = norm(x)
                    if single(x):
                        add_imp((v, True), (x, True))
                continue
            parts = [_unparen(x) for x in e.split(' || ')] if ' || ' in e and ' && ' not in e else None
            if parts and all(re.fullmatch(r'_\d+', x) for x in parts):
                for x in parts:
                    x = norm(x)
                    if single(x):
                        add_imp((v, False), (x, False))
                continue
            m2 = re.fullmatch(r'!\(?(_\d+)\)?', e)
            if m2 and single(norm(m2.group(1))):
                x = norm(m2.group(1))
                add_imp((v, True), (x, False))
                add_imp((v, False), (x, True))
        else:
            arms = []
            for i in idx:
                m = re.match(r'^\s*' + v + r' = (.+);$', lines[i])
                arms.append((_unparen(m.group(1)) if m else None, i))
            if all(e is not None for e, _ in arms):
                two_arm[v] = arms

    def closure_now(gs):
        out, todo = set(gs), list(gs)
        while todo:
            g = todo.pop()
            for h in imp.get(g, ()):
                if h not in out:
                    out.add(h)
                    todo.append(h)
        return out

    # the two-arm rule needs what the arms imply: to a fixpoint
    grown = True
    while grown:
        grown = False
        for v, arms in two_arm.items():
            for pol in (True, False):
                sets = []
                for e, i in arms:
                    if e == ('false' if pol else 'true'):
                        sets.append(every)
                        continue
                    s = set()
                    if re.fullmatch(r'_\d+', e) and single(norm(e)):
                        s |= closure_now({(norm(e), pol)})
                    blk = block_of(i)
                    if blk and blk[0] >= 1:
                        s |= closure_now(block_guards[blk[0]] - block_guards[blk[0] - 1])
                    sets.append(s)
                real = [s for s in sets if s is not every]
                common = set.intersection(*real) if real else set()
                for g in common:
                    if g not in imp.get((v, pol), ()):
                        add_imp((v, pol), g)
                        grown = True

    closure_cache = {}

    def closure(gs):
        if gs in closure_cache:
            return closure_cache[gs]
        out, todo = set(gs), list(gs)
        while todo:
            g = todo.pop()
            for h in imp.get(g, ()):
                if h not in out:
                    out.add(h)
                    todo.append(h)
        out = frozenset(out)
        closure_cache[gs] = out
        return out

    uses = {}  # variable -> [(guards at the read, the variable the read's statement assigns or None)]
    parsed = []
    for i, ln in enumerate(lines):
        if _GS_DECL.match(ln):
            parsed.append(None)
            continue
        m = _GS_ASSIGN.match(ln)
        if m:
            target, start = m.group(2), len(ln) - len(m.group(4)) - 1
        else:
            target, start = None, 0
        expr = ln[start:-1] if m else ln
        sels = _gs_selects(expr, booleans)
        parsed.append((target, start) if m else None)
        for vm in _GS_VAR.finditer(expr):
            p = vm.start()
            g = set(block_guards[i])
            dead = False
            for cond, ts, fs, _ in sels:
                c = norm(cond)
                if c in ('true', 'false'):  # the arm a literal never takes reads nothing
                    dead = dead or (fs if c == 'true' else ts)[0] <= p < (fs if c == 'true' else ts)[1]
                    continue
                if not single(c):
                    continue
                if ts[0] <= p < ts[1]:
                    g.add((c, True))
                elif fs[0] <= p < fs[1]:
                    g.add((c, False))
            if not dead:
                uses.setdefault(vm.group(1), []).append((frozenset(g), target))
    top = None
    guard = {v: top for v in assigns}
    changed = True
    while changed:
        changed = False
        for v in assigns:
            acc = top
            for g, target in uses.get(v, []):
                if target is not None and target in assigns:
                    tg = guard[target]
                    s = top if tg is top else closure(g | tg)
                else:
                    s = closure(g)
                if s is top or any((c, not p) in s for c, p in s):  # never read, or read under a contradiction
                    continue
                acc = s if acc is top else (acc & s)
            if acc != guard[v]:
                guard[v] = acc
                changed = True
    return types.SimpleNamespace(a=a, b=b, lines=lines, parsed=parsed, guard=guard, uses=uses, imp=imp,
                                 closure=closure, norm=norm, single=single, booleans=booleans,
                                 assigns=assigns, block_guards=block_guards)


def pass_guardsel(text):
    """A value read only where a condition c holds (inside the chosen arm of selects on c, directly or through the
    values it feeds) never shows what a select on c inside its own definition gives when c does not hold: that select
    is its chosen arm. Renut's lights select every term on the light's flag (`dk_sel(f, clamp(...), old)`) and then
    add it only under the same flag (`mix(acc, (t * k) + acc, bvec3(f))`): the selects go (20 in the fur shader).
    A greatest fixpoint over every variable's readers; the conditions are variables with one value a run: assigned
    once, or once in each arm of one if / else. Not in a body with loops (a condition could change between the reads).
    Exact: a value changes only in runs where nothing reads it."""
    an = _gs_analyse(text)
    if an is None:
        return text
    a, b, lines, parsed, guard, norm, booleans = an.a, an.b, an.lines, an.parsed, an.guard, an.norm, an.booleans
    count = 0
    for i, info in enumerate(parsed):
        if not info:
            continue
        target, start = info
        g = guard.get(target)
        if not g:
            continue
        expr = lines[i][start:-1]
        while True:
            for cond, ts, fs, (cs, ce) in _gs_selects(expr, booleans):
                c = norm(cond)
                if (c, True) in g:
                    keep = expr[ts[0]:ts[1]]
                elif (c, False) in g:
                    keep = expr[fs[0]:fs[1]]
                else:
                    continue
                expr = expr[:cs] + '(' + keep.strip() + ')' + expr[ce:]
                count += 1
                break
            else:
                break
        lines[i] = lines[i][:start] + expr + ';'
    if not count:
        return text
    return text[:a] + '\n'.join(lines) + text[b:]


# ---------------------------------------------------------------------------------------------------------------------
# pass: lightbranch — a light's work skipped where the light does not reach (2026-10-20, constant 911, A/B)

LIGHTBRANCH_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_911\n#define SPIRV_CROSS_CONSTANT_ID_911 0u\n#endif\n'
                    'const uint g_banjoLightBranch = SPIRV_CROSS_CONSTANT_ID_911;\n')
_LB_LIST_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lightbranch_shaders.txt')
_LB_FORBIDDEN = re.compile(r'\b(texture\w*|texelFetch\w*|dFd\w+|fwidth\w*|discard|out_var_\w+|gl_FragDepth|return|'
                           r'imageStore|atomic\w*)\b')


def _lb_list():
    try:
        return {ln.split('#')[0].strip().upper() for ln in open(_LB_LIST_PATH, encoding='utf-8')
                if ln.split('#')[0].strip()}
    except OSError:
        return set()


_LIGHTBRANCH = _lb_list()


def pass_lightbranch(text, name=None):
    """After guardsel and deadcomp a light's work is read only where its attenuation test c holds, except the sums it
    adds to (`acc2 = mix(acc, x + acc, bvecN(f))` with f => c, which keep acc where c does not hold). The statements
    after `bool c = ...;` up to the last one whose results are read later go into `if (g_banjoLightBranch == 0u || c)`
    with an else that gives each sum its previous value (the declarations of what is read later move ahead of it).
    Specialization constant 911 (0 by default: the if folds away, the code as before; banjo_deko3d_light_branch gives
    1): warps whose pixels are all out of a light's reach skip it. Exact: with c true the same statements run; with c
    false nothing reads their results but the sums, which get the value their select gives. Not over texture fetches,
    derivatives, discards or outputs. Only the shaders of tools/lightbranch_shaders.txt (an A/B for the console)."""
    if name is None or name.upper() not in _LIGHTBRANCH or 'SPIRV_CROSS_CONSTANT_ID_911' in text:
        return text
    an = _gs_analyse(text)
    if an is None:
        return text
    lines, guard, closure, norm, single = an.lines, an.guard, an.closure, an.norm, an.single
    ind_of = [len(ln) - len(ln.lstrip(' \t')) for ln in lines]
    # every read of each variable: (line, assigning target or None)
    reads = {}
    for i, ln in enumerate(lines):
        m = _GS_ASSIGN.match(ln)
        expr = ln[len(ln) - len(m.group(4)) - 1:-1] if m else ln
        if _GS_DECL.match(ln):
            continue
        for vm in _GS_VAR.finditer(expr):
            reads.setdefault(vm.group(1), []).append(i)
    edits = []  # (start, end, cond, hoisted [(type, var)], else [(var, value)])
    taken_until = -1
    for i, ln in enumerate(lines):
        m = re.match(r'^([ \t]*)bool (_\d+) = (.+);$', ln)
        if not m or i <= taken_until or not single(m.group(2)):
            continue
        ind, c = m.group(1), m.group(2)
        # the block's statements after the condition: whole lines at this level (nested blocks taken whole)
        ends = []
        j = i + 1
        while j < len(lines):
            s = lines[j].strip()
            if not s:
                j += 1
                continue
            if ind_of[j] < len(ind) or s == '}' and ind_of[j] == len(ind):
                break
            if ind_of[j] > len(ind):
                break  # not expected right after a statement at this level
            k = j
            if s.startswith('if (') or s == 'else':
                # take the if / else blocks whole
                k = j + 1
                while k < len(lines):
                    if lines[k].strip() == '{' and ind_of[k] == len(ind):
                        d = 0
                        for e in range(k, len(lines)):
                            if lines[e].strip() == '{':
                                d += 1
                            elif lines[e].strip() == '}':
                                d -= 1
                                if d == 0:
                                    k = e
                                    break
                        if k + 1 < len(lines) and lines[k + 1].strip() == 'else':
                            k += 2
                            continue
                        break
                    k += 1
            ends.append(k)
            j = k + 1
        best = None
        for e in ends:
            region = range(i + 1, e + 1)
            if any(_LB_FORBIDDEN.search(lines[r]) for r in region):
                break
            ok, hoist, elses = True, [], []
            assigned = {}
            for r in region:
                mm = _GS_ASSIGN.match(lines[r])
                dm = re.match(r'^\s*(' + _GS_TYPES + r') (_\d+);$', lines[r])
                if mm:
                    assigned.setdefault(mm.group(2), r)
                elif dm:
                    assigned.setdefault(dm.group(2), r)
            for v, first in assigned.items():
                later = [r for r in reads.get(v, []) if r > e]
                if not later:
                    continue
                g = guard.get(v)
                if g is not None and (c, True) in closure(g):
                    tm = re.match(r'^\s*(' + _GS_TYPES + r') ' + v + r'\b', lines[first])
                    hoist.append((tm.group(1) if tm else None, v))
                    continue
                # a sum: `T v = mix(P, X, bvecN(f));` assigned once in the region, at its level, with f => c
                defs = [r for r in region if (_GS_ASSIGN.match(lines[r]) or [None, None, None])[2] == v]
                sm = re.match(r'^[ \t]*(vec[234]|float) ' + v + r' = mix\((.*)\);$', lines[defs[0]]) if len(
                    defs) == 1 and ind_of[defs[0]] == len(ind) else None
                if sm:
                    args = _split_args(sm.group(2))
                    sel = args[2].strip() if len(args) == 3 else ''
                    fm = re.fullmatch(r'bvec[234]\((_\d+)\)', sel)
                    f = norm(fm.group(1) if fm else sel)
                    prev = args[0].strip()
                    # a region-local copy of an outside value (`vec3 p = acc.xyz;`, assigned once): its expression
                    pm = re.fullmatch(r'(_\d+)', prev)
                    if pm and pm.group(1) in assigned:
                        pdefs = [r for r in region if (_GS_ASSIGN.match(lines[r]) or [None, None, None])[2] ==
                                 pm.group(1)]
                        pd = _GS_ASSIGN.match(lines[pdefs[0]]) if len(pdefs) == 1 else None
                        if pd and not pd.group(3):
                            prev = '(' + pd.group(4).strip() + ')'
                    prev_vars = _GS_VAR.findall(prev)
                    if (re.fullmatch(r'_\d+', f) and single(f) and (c, True) in closure(frozenset([(f, True)])) and
                            all(pv not in assigned for pv in prev_vars)):
                        hoist.append((sm.group(1), v))
                        elses.append((v, prev))
                        continue
                ok = False
                break
            if not ok:
                continue
            if any(t is None for t, _ in hoist):
                continue
            n_stmt = sum(1 for r in region if _GS_ASSIGN.match(lines[r]))
            if n_stmt >= 8:
                best = (i + 1, e, c, hoist, elses)
        if best:
            edits.append((best[0], best[1], best[2], best[3], best[4], ind))
            taken_until = best[1]
    if not edits:
        return text
    out = list(lines)
    for start, end, c, hoist, elses, ind in reversed(edits):
        names = {v for _, v in hoist}
        body = []
        for r in range(start, end + 1):
            ln = out[r]
            mm = re.match(r'^([ \t]*)(' + _GS_TYPES + r') (_\d+)( = .*;|;)$', ln)
            if mm and mm.group(3) in names:
                if mm.group(4) == ';':
                    continue  # declared ahead
                ln = f'{mm.group(1)}{mm.group(3)}{mm.group(4)}'
            body.append('    ' + ln if ln.strip() else ln)
        block = [f'{ind}{t} {v};' for t, v in hoist]
        block.append(f'{ind}if (g_banjoLightBranch == 0u || {c})')
        block.append(f'{ind}{{')
        block.extend(body)
        block.append(f'{ind}}}')
        if elses:
            block.append(f'{ind}else')
            block.append(f'{ind}{{')
            block.extend(f'{ind}    {v} = {p};' for v, p in elses)
            block.append(f'{ind}}}')
        out[start:end + 1] = block
    text = text[:an.a] + '\n'.join(out) + text[an.b:]
    return insert_before_main(text, LIGHTBRANCH_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: maskgate — the work a 0 / 1 mask multiplies away, in a branch on the mask
# Port 1182 (mf2_nx, MasaGratoR, 2026-12-26: its nx_shaders/early_mask.cpp, for Mafia II's edge AA and one light shader).

_MG_LIST_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'maskgate_shaders.txt')


def _mg_list(path=_MG_LIST_PATH):
    """{hash: (the mask's text or '', whether fetches of an implicit level may move)}"""
    out = {}
    try:
        for ln in open(path, encoding='utf-8'):
            parts = ln.split('#')[0].split(None, 1)
            if parts:
                rest = parts[1].strip() if len(parts) > 1 else ''
                level0 = bool(re.match(r'level0\b', rest))
                out[parts[0].upper()] = (re.sub(r'\s+', '', rest[6:] if level0 else rest), level0)
    except OSError:
        pass
    return out


_MASKGATE = _mg_list()
_MG_TOKEN = re.compile(r'\s*(?:(\d+\.\d*(?:e[-+]?\d+)?f?|\.\d+f?|0x[0-9a-fA-F]+u?|\d+u?)|([A-Za-z_]\w*)|'
                       r'(<<|>>|<=|>=|==|!=|&&|\|\||\^\^|[-+*/%<>&|^!~?:(),.\[\]]))')
_MG_LEVELS = (('||',), ('^^',), ('&&',), ('|',), ('^',), ('&',), ('==', '!='), ('<', '>', '<=', '>='), ('<<', '>>'), ('+', '-'),
              ('*', '/', '%'))
# Functions whose result is finite for zeros (and finite arguments), so that a value they read may be 0 in place of its own.
_MG_FINITE = {'abs', 'min', 'max', 'clamp', 'dot', 'mix', 'exp2', 'exp', 'sqrt', 'floor', 'fract', 'ceil', 'trunc', 'sin', 'cos',
              'sign', 'step', 'float', 'int', 'uint', 'bool', 'dk_sel', 'vec2', 'vec3', 'vec4', 'bvec2', 'bvec3', 'bvec4'}
_MG_IMPURE = re.compile(r'\b(discard|return|break|continue|for|while|do|switch|imageStore|imageAtomic\w*|atomic\w*|memoryBarrier\w*|'
                        r'barrier|out_var_\w+|gl_FragDepth|gl_\w+Out|DK_OUT\w*)\b')
_MG_DERIVATIVE = re.compile(r'\b(dFd\w+|fwidth\w*|textureQueryLod)\b')
_MG_IMPLICIT = re.compile(r'\b(?:texture|textureProj|textureOffset|textureProjOffset)\s*\(')
_MG_TYPE = re.compile(r'^\s*(?:highp |mediump |lowp )?(' + _GS_TYPES + r') (_\d+)( = |;)')
_MG_TARGET = re.compile(r'^\s*(?:' + _GS_TYPES + r' )?([A-Za-z_]\w*)((?:\.[xyzwrgba]+)?)((?:\[[^\]]*\])*) = (.*);$')


class _MgReader:
    """One expression: which of its lanes are 0 wherever the mask is 0, and what it reads: (variable, its lanes, whether a
    0 in its place gives the same result there: only a factor of a product with a 0, through functions that stay finite)."""

    def __init__(self, text, zero):
        self.t, self.at, self.zero = [], 0, zero
        i, text = 0, text.strip()
        while i < len(text):
            m = _MG_TOKEN.match(text, i)
            if not m:
                raise ValueError('token')
            self.t.append(m.group(1) and ('n', m.group(1)) or m.group(2) and ('i', m.group(2)) or ('o', m.group(3)))
            i = m.end()

    def run(self):
        v = self.ternary()
        if self.at != len(self.t):
            raise ValueError('left over')
        return v

    def peek(self, *ops):
        return self.at < len(self.t) and self.t[self.at][0] == 'o' and self.t[self.at][1] in ops

    def eat(self, op):
        if not self.peek(op):
            raise ValueError(op)
        self.at += 1

    @staticmethod
    def spread(z, n):
        return z if len(z) == n else z * n if len(z) == 1 else None

    def join(self, a, b, how):  # a value's lanes: a tuple (length 1: a scalar), None: of any width, none of them 0
        if a is None or b is None:
            return (a if b is None else b) if how == 'or' else None
        n = max(len(a), len(b))
        a, b = self.spread(a, n), self.spread(b, n)
        if a is None or b is None:
            raise ValueError('widths')
        return tuple(x or y if how == 'or' else x and y for x, y in zip(a, b))

    @staticmethod
    def hide(reads):
        return [(v, lanes, True if safe is not None else None) for v, lanes, safe in reads]

    @staticmethod
    def risk(reads):  # through a function that may make an infinity of a 0
        return [(v, lanes, safe if safe is True else None) for v, lanes, safe in reads]

    def ternary(self):
        c, rc = self.binary(0)
        if not self.peek('?'):
            return c, rc
        self.at += 1
        a, ra = self.ternary()
        self.eat(':')
        b, rb = self.ternary()
        return self.join(a, b, 'and'), rc + ra + rb

    def binary(self, level):
        if level == len(_MG_LEVELS):
            return self.unary()
        a, ra = self.binary(level + 1)
        while self.peek(*_MG_LEVELS[level]):
            op = self.t[self.at][1]
            self.at += 1
            b, rb = self.binary(level + 1)
            if op == '*':
                # a factor is hidden where every lane of the other is 0
                ha, hb = b is not None and all(b), a is not None and all(a)
                a, ra = self.join(a, b, 'or'), (self.hide(ra) if ha else ra) + (self.hide(rb) if hb else rb)
            elif op in '+-':
                a, ra = self.join(a, b, 'and'), ra + rb
            elif op in ('/', '%'):
                a, ra = None, ra + self.risk(rb)
            else:
                a, ra = None, ra + rb
        return a, ra

    def unary(self):
        if self.peek('-', '+'):
            self.at += 1
            return self.unary()
        if self.peek('!', '~'):
            self.at += 1
            return None, self.unary()[1]
        return self.postfix(*self.primary())

    def postfix(self, z, reads, var=None):
        while self.peek('.', '['):
            if self.peek('['):
                self.at += 1
                _, more = self.ternary()
                self.eat(']')
                z, reads, var = None, reads + ([(var, None, False)] if var else []) + more, None
                continue
            self.at += 1
            kind, sw = self.t[self.at]
            self.at += 1
            if kind != 'i' or not re.fullmatch(r'[xyzwrgba]{1,4}', sw):
                z, reads, var = None, reads + ([(var, None, False)] if var else []), None  # a member
                continue
            lanes = ['xyzwrgba'.index(c) & 3 for c in sw]
            if z is not None and max(lanes) >= len(z):
                raise ValueError('swizzle')
            if var:
                reads, var = reads + [(var, tuple(lanes), False)], None
            z = None if z is None else tuple(z[k] for k in lanes)
        return z, reads + ([(var, None, False)] if var else [])

    def primary(self):
        if self.at >= len(self.t):
            raise ValueError('end')
        kind, s = self.t[self.at]
        self.at += 1
        if kind == 'n':
            zero = re.fullmatch(r'0*\.?0*(?:e[-+]?\d+)?[fu]?', s) is not None
            return ((True,) if zero else None), []
        if kind == 'o':
            if s != '(':
                raise ValueError(s)
            v = self.ternary()
            self.eat(')')
            return v
        if not self.peek('('):
            if re.fullmatch(r'_\d+', s):
                return self.zero(s), [], s
            return None, []
        self.at += 1
        args = []
        while not self.peek(')'):
            args.append(self.ternary())
            if self.peek(','):
                self.at += 1
        self.eat(')')
        zs, reads = [a[0] for a in args], [r for a in args for r in a[1]]
        if s not in _MG_FINITE and not s.startswith(('texture', 'texelFetch')):
            return None, self.risk(reads)
        if s in ('vec2', 'vec3', 'vec4'):
            n = int(s[3])
            if len(zs) == 1:
                z = None if zs[0] is None else self.spread(zs[0], n) or zs[0][:n]
            elif None in zs:  # widths not known: only all lanes together
                z = None
                if len(zs) == n:
                    z = tuple(bool(x and x[0]) for x in zs)
            else:
                z = tuple(x for a in zs for x in a)
                if len(z) != n:
                    z = None
            return z, reads
        if s in ('abs', 'sqrt', 'floor', 'trunc', 'float') and len(zs) == 1:
            return zs[0], reads
        if s in ('min', 'max') and len(zs) == 2:
            return self.join(zs[0], zs[1], 'and'), reads
        if s == 'clamp' and len(zs) == 3 and zs[1] is not None and all(zs[1]) and not args[2][1]:
            return zs[0], reads  # clamp(x, 0, a constant): 0 for x = 0 (a constant below 0 is no clamp of a shader's)
        if s in ('mix', 'dk_sel') and len(zs) == 3:
            pair = zs[:2] if s == 'mix' else zs[1:]
            return self.join(pair[0], pair[1], 'and'), reads
        if s == 'dot' and len(zs) == 2:
            z = self.join(zs[0], zs[1], 'or')
            ra, rb = args[0][1], args[1][1]
            if zs[1] is not None and all(zs[1]):
                ra = self.hide(ra)
            if zs[0] is not None and all(zs[0]):
                rb = self.hide(rb)
            return (None if z is None or len(z) < 2 or not all(z) else (True,)), ra + rb
        return None, reads


class _MgItem:
    """A whole statement of main's top level (an if with its blocks is one; statements that write one variable are one)."""

    def __init__(self, lines):
        self.lines = lines


def _mg_items(lines):
    """main's body as items, or None. The indentation is spirv-cross's: the top level at 4 spaces."""
    items, i = [], 0
    while i < len(lines):
        if not lines[i].strip():
            i += 1
            continue
        if not re.match(r'^    \S', lines[i]):
            return None
        block = [lines[i]]
        i += 1
        while not block[-1].rstrip().endswith((';', '}')) or (i < len(lines) and lines[i] == '    else'):
            if i >= len(lines):
                return None
            block.append(lines[i])  # a condition, a hint, else
            i += 1
            if block[-1] == '    {':
                while i < len(lines) and lines[i] != '    }':
                    block.append(lines[i])
                    i += 1
                if i >= len(lines):
                    return None
                block.append(lines[i])
                i += 1
        items.append(_MgItem(block))
    # the writes of one variable together (`vec4 _9; if (..) { _9 = ..; } _9 = .. _9 ..;`)
    first, k = {}, 0
    while k < len(items):
        for ln in items[k].lines:
            m = _MG_TARGET.match(ln) or _MG_TYPE.match(ln)
            name = m and (m.group(1) if m.re is _MG_TARGET else m.group(2))
            if name and re.fullmatch(r'_\d+', name):
                at = first.setdefault(name, k)
                if at < k:
                    items[at:k + 1] = [_MgItem([x for it in items[at:k + 1] for x in it.lines])]
                    first = {v: min(p, at) for v, p in first.items()}
                    k = at
                    break
        k += 1
    return items


def _mg_scan(item, zero, impure_names):
    """The item's variables (type or None), whether it may move, its reads and (one plain assignment) its value's lanes."""
    item.writes, item.reads, item.z, item.pure = {}, [], {}, True
    whole = '\n'.join(item.lines)
    if _MG_IMPURE.search(whole) or any(re.search(r'\b' + n + r'\b', whole) for n in impure_names):
        item.pure = False
    plain = len(item.lines) == 1
    for ln in item.lines:
        s = ln.strip()
        if s in ('{', '}', 'else', '') or s == 'SPIRV_CROSS_BRANCH':
            continue
        t = _MG_TYPE.match(ln)
        if t:
            item.writes[t.group(2)] = t.group(1)
            if t.group(3) == ';':
                continue
        m = _MG_TARGET.match(ln)
        expr = m.group(4) if m else s
        if m:
            if re.fullmatch(r'_\d+', m.group(1)) and not m.group(3):
                item.writes.setdefault(m.group(1), None)
            else:
                item.pure = False
        try:
            if not m:
                raise ValueError('no assignment')
            z, reads = _MgReader(expr, zero).run()[:2]
            if plain and t and not m.group(2):
                n = int(t.group(1)[-1]) if t.group(1).startswith('vec') else 1
                if t.group(1) in ('float', 'vec2', 'vec3', 'vec4') and z is not None and len(z) in (1, n):
                    item.z[t.group(2)] = z * n if len(z) == 1 else z
        except (ValueError, IndexError):
            reads = [(v, None, None) for v in _GS_VAR.findall(expr)]
        item.reads += reads
    own = set(item.writes)
    item.reads = [r for r in item.reads if r[0] not in own or not plain]


def _mg_slice(items, writer, roots):
    out, work = set(), list(roots)
    while work:
        k = work.pop()
        if k in out:
            continue
        out.add(k)
        work += [writer[v] for v, _, _ in items[k].reads if v in writer and writer[v] != k]
    return out


def _mg_try(items, mask, var, impure_names, level0):
    """(weight, first reader, gated items, items to move ahead, what is read outside, var) for the mask item 'mask' (it
    writes var), or None."""
    lanes = {var: (True,)}
    writer = {}
    for k, it in enumerate(items):
        _mg_scan(it, lambda v: lanes.get(v), impure_names)
        if k == mask:
            it.z = {var: (True,)}
        for v in it.writes:
            writer[v] = k
        lanes.update(it.z)
    ahead = _mg_slice(items, writer, [mask])
    if any(not items[k].pure for k in ahead):
        return None

    def movable(k):
        whole = '\n'.join(items[k].lines)
        return items[k].pure and k not in ahead and not _MG_DERIVATIVE.search(whole) and (level0 or not _MG_IMPLICIT.search(whole))
    gated = {k for k in range(len(items)) if movable(k)}
    readers = {}
    for k, it in enumerate(items):
        for v, used, safe in it.reads:
            if v in writer and writer[v] != k:
                readers.setdefault(writer[v], []).append((k, v, used, safe))
    changed = True
    while changed:
        changed = False
        for k in sorted(gated):
            for r, v, used, safe in readers.get(k, []):
                z = items[k].z.get(v)
                if r in gated or safe is True or (z is not None and all(z[c] for c in (used or range(len(z))))):
                    continue
                gated.discard(k)
                changed = True
                break
    gated = {k for k in gated if readers.get(k)}
    if not gated:
        return None
    outside = [r for k in gated for r, _, _, _ in readers[k] if r not in gated]
    if not outside:
        return None
    # The branch stands before the first statement that reads what it makes; what it and the mask need comes before it.
    first = min(outside)
    needed = _mg_slice(items, writer, [mask] + sorted(gated)) - gated
    if any(not items[k].pure for k in needed if k >= first):
        return None
    if any(k in needed for k in outside if k < first):
        return None
    if needed & set(outside):  # an input of the branch reads what the branch makes
        return None
    text = '\n'.join(ln for k in gated for ln in items[k].lines)
    weight = len(re.findall(r'\btex(?:ture|elFetch)\w*\s*\(', text)) * 24 + text.count(' = ')
    exported = sorted({v for k in gated for r, v, _, _ in readers[k] if r not in gated}, key=lambda v: int(v[1:]))
    return weight, first, gated, needed, exported, var


def pass_maskgate(text, name=None, config=None):
    """The listed pixel shaders (tools/maskgate_shaders.txt): `A * M` and `A * M + B` with M = float(a comparison) are 0 and B
    where the comparison fails, whatever A is. What only such products read (A's fetches and arithmetic, and whatever is
    itself 0 there: a colour that is a sum of such products) goes into one branch on M, its variables 0 outside it; what M needs moves
    ahead of the branch. Constant 911 (banjo_deko3d_light_branch, lightbranch's; A/B 15) turns it on: without it the
    condition folds to true, the code as before. The same bits, but where the skipped A is an infinity or a NaN in a
    multiply that is not the Xenos' (0 there: port 612's uam and this agree). The peer matched its translator's text by whole
    statements; this one works on the variables of spirv-cross's text.
    A fetch that takes its level from the pixels around it stays out (its neighbours may not be in the branch): a line's
    word level0 says that the shader's textures have one level.
    Only listed shaders: the peer had it on for every light and found four of six slower (their masks are seldom 0 and a
    branch costs)."""
    if config is None:
        config = _MASKGATE.get(name.upper()) if name else None
    if config is None or 'void main()\n{' not in text:
        return text
    want, level0 = config
    span = main_span(text)
    if not span:
        return text
    a, b = span
    head, body = text[:a], text[a:b]
    # Globals that code may write, and the functions that name one: what touches them stays where it is.
    before = text[:text.index('void main()')]
    impure = set(re.findall(r'^(?:highp )?' + _GS_TYPES + r' (\w+)(?: = [^;]*)?;$', before, re.M))
    for m in re.finditer(r'^[\w ]+ (\w+)\([^;{]*\)\n\{', before, re.M):
        end = matching(before, m.end() - 1, '{', '}')
        if any(re.search(r'\b' + n + r'\b', before[m.end():end]) for n in impure):
            impure.add(m.group(1))
    lines = body.split('\n')
    # Each comparison made a float gets a variable of its own.
    numbers = [int(n) for n in re.findall(r'\b_(\d+)\b', text)]
    fresh, made = max(numbers, default=0) + 1, []
    out = []
    for ln in lines:
        if re.match(r'^    \S', ln) and ln.endswith(';') and ' = ' in ln:
            pos = 0
            while True:
                m = re.compile(r'\bfloat\(').search(ln, pos)
                if not m:
                    break
                close = matching(ln, m.end() - 1, '(', ')')
                inner = ln[m.end():close] if close > 0 else ''
                bare = _unparen(inner)
                if close < 0 or not (re.fullmatch(r'!?_\d+', bare) and re.search(r'\bbool ' + bare.lstrip('!') + r'\b', text) or
                                     re.search(r'(?<![<>])[<>]=?(?![<>=])|[!=]=', bare) and '?' not in bare and '&&' not in bare and
                                     '||' not in bare):
                    pos = m.end()
                    continue
                if re.fullmatch(r'    float _\d+ = ', ln[:m.start()]) and ln[close:] == ');':
                    made.append(re.match(r'    float (_\d+)', ln).group(1))
                    break
                out.append(f'    float _{fresh} = float({inner});')
                made.append(f'_{fresh}')
                ln = ln[:m.start()] + f'_{fresh}' + ln[close + 1:]
                pos = m.start()
                fresh += 1
        out.append(ln)
    items = _mg_items(out)
    if not items:
        return text
    best = None
    for k, it in enumerate(items):
        m = re.match(r'^    float (_\d+) = (float\(.*\));$', it.lines[0]) if len(it.lines) == 1 else None
        if not m or m.group(1) not in made or (want and want not in re.sub(r'\s+', '', m.group(2))):
            continue
        try:
            got = _mg_try(items, k, m.group(1), impure, level0)
        except (ValueError, IndexError):
            got = None
        if got and got[0] >= 24 and (best is None or got[0] > best[0]):
            best = got
    if not best:
        return text
    _, first, gated, needed, exported, var = best
    types = {}
    for it in items:
        for ln in it.lines:
            t = _MG_TYPE.match(ln)
            if t:
                types.setdefault(t.group(2), t.group(1))
    if any(v not in types for v in exported):
        return text

    def zero_of(t):
        base = {'b': 'false', 'i': '0', 'u': '0u'}.get(t[0], '0.0') if t != 'float' else '0.0'
        return base if 'vec' not in t else f'{t}({base})'
    new = [ln for k in range(first) if k not in gated for ln in items[k].lines]
    new += [ln for k in sorted(needed) if k >= first for ln in items[k].lines]
    new += [f'    {types[v]} {v} = {zero_of(types[v])};' for v in exported]
    new += [f'    if (g_banjoLightBranch == 0u || {var} != 0.0)', '    {']
    for k in sorted(gated):
        for ln in items[k].lines:
            t = _MG_TYPE.match(ln)
            if t and t.group(2) in exported:
                if t.group(3) == ';':
                    continue
                ln = ln.replace(f'{t.group(1)} {t.group(2)}', t.group(2), 1)
            new.append('    ' + ln)
    new.append('    }')
    new += [ln for k in range(first, len(items)) if k not in gated and k not in needed for ln in items[k].lines]
    text = head + '\n' + '\n'.join(new) + '\n' + text[b:]
    return text if 'SPIRV_CROSS_CONSTANT_ID_911' in text else insert_before_main(text, LIGHTBRANCH_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: nullps — a diagnostic: the listed pixel shaders discard at once (2026-10-20, constant 912)

NULLPS_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_912\n#define SPIRV_CROSS_CONSTANT_ID_912 0u\n#endif\n'
               'const uint g_banjoNullPs = SPIRV_CROSS_CONSTANT_ID_912;\n')
_NULLPS_LIST_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'nullps_shaders.txt')


def _nullps_list():
    try:
        return {ln.split('#')[0].strip().upper() for ln in open(_NULLPS_LIST_PATH, encoding='utf-8')
                if ln.split('#')[0].strip()}
    except OSError:
        return set()


_NULLPS = _nullps_list()


def pass_nullps(text, name=None):
    """Diagnostic (banjo_renut_diag_null_ps, constant 912 = 1): the listed pixel shaders (tools/nullps_shaders.txt, the
    fur family, which discard already) discard as their first statement, so the console's per-shader GPU profile shows
    what their draws cost without the pixel work (vertex shading, rasterisation, the pixel launches): the fur's vertex
    share. 0 (default): the branch folds away, the shader as before. Not a picture to keep (the fur vanishes)."""
    if name is None or name.upper() not in _NULLPS or 'SPIRV_CROSS_CONSTANT_ID_912' in text or 'discard' not in text:
        return text
    m = re.search(r'\nvoid main\(\)\n\{\n', text)
    if not m:
        return text
    text = text[:m.end()] + '    if (g_banjoNullPs != 0u)\n    {\n        discard;\n    }\n' + text[m.end():]
    return insert_before_main(text, NULLPS_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: aw4 — a bone row's four address-window words as one 16-byte load (2026-10-20)

AW4_DECL = ('layout(binding = 15, std430) readonly buffer type_ByteAddressBuffer4\n{\n    uvec4 _m0[];\n} '
            'g_DkAddressWindow4;\n')
AW4_INDEX_RE = re.compile(r'\(g_UboShared\.v\[35u\]\.x \+ (?:min\(\((_\d+) \+ \(uint\((_\d+)(?: \+ (\d+))?\) \* 4u\)\), '
                          r'(_\d+)\)|\((_\d+) \+ \(uint\((_\d+)(?: \+ (\d+))?\) \* 4u\)\))\) >> 2u')


def pass_aw4(text):
    """The vertex fetch from memory (g_DkAddressWindow, shader_common.h vfetchMemory) reads a bone row as four words
    W, W + 1, W + 2, W + 3 (four 32-bit loads and the index adds). Where W is provably a multiple of 4 the row is one
    uvec4 load of the same binding (a second view, g_DkAddressWindow4) at W >> 2. W = (window offset + slot base +
    4 * (I + k)) >> 2, and each part is a multiple of 16 bytes: the window offset (SharedConstants.vertex_fetch_data's
    low byte) and the slot base (vertex_fetch_slots, minus the endian bits) because render/draw.cpp's fetch copies
    start at 16-byte multiples of 256-byte aligned allocations; 4 * (I + k) because I is `int(floor(x)) * K` with K a
    multiple of 4 and k one too; the clamp min(..., C) because C is vertex_fetch_bytes - 16 (a multiple of 16). Only
    rows whose four loads and index definitions are all in one block at the same level (the loads run there anyway)."""
    span = main_span(text)
    if not span or 'g_DkAddressWindow._m0[' not in text or 'g_DkAddressWindow4' in text:
        return text
    a, b = span
    body = text[a:b]
    lines = body.split('\n')
    defs = {}  # name -> (line index, indentation, expression)
    for i, ln in enumerate(lines):
        m = re.match(r'^([ \t]*)(?:uint|int) (_\d+) = (.+);$', ln)
        if m:
            defs[m.group(2)] = (i, m.group(1), m.group(3))

    def mult16_int(name):  # I with 4 * I a multiple of 16
        d = defs.get(name)
        if not d:
            return False
        m = re.fullmatch(r'int\(floor\([^;]*\)\) \* (\d+)', d[2])
        return bool(m) and int(m.group(1)) % 4 == 0

    def slot_base(name):
        d = defs.get(name)
        return bool(d) and re.fullmatch(r'g_UboShared\.v\[\d+u\]\.[xyzw] & 4294967292u', d[2]) is not None

    def clamp_bound(name):
        d = defs.get(name)
        return bool(d) and d[2] == 'max(g_UboShared.v[60u].w, 16u) - 16u'

    load_lines = {}
    for i, ln in enumerate(lines):
        for v in re.findall(r'g_DkAddressWindow\._m0\[(_\d+)\]', ln):
            load_lines.setdefault(v, []).append(i)
    inserts = {}  # line index -> lines to insert after it
    replace = {}  # word index variable -> 'Q.x'
    rows = 0
    for w, (wi, ind, expr) in defs.items():
        m = AW4_INDEX_RE.fullmatch(expr)
        if not m or w not in load_lines:
            continue
        if m.group(1):
            base, i_var, k, bound = m.group(1), m.group(2), m.group(3), m.group(4)
            if not clamp_bound(bound):
                continue
        else:
            base, i_var, k = m.group(5), m.group(6), m.group(7)
        if not slot_base(base) or not mult16_int(i_var) or (k is not None and int(k) % 4):
            continue
        sibs = {}
        for s, (si, sind, sexpr) in defs.items():
            mm = re.fullmatch(re.escape(w) + r' \+ ([123])u', sexpr)
            if mm and sind == ind and s in load_lines:
                sibs[int(mm.group(1))] = (s, si)
        if len(sibs) != 3:
            continue
        group = [(w, wi)] + [sibs[n] for n in (1, 2, 3)]
        last = max(i for _, i in group)
        first_load = min(min(load_lines[v]) for v, _ in group)
        if first_load <= last:
            continue
        # every load at the definitions' level of the same block: no line between leaves the block or nests deeper
        ok = True
        end = max(max(load_lines[v]) for v, _ in group)
        for j in range(wi, end + 1):
            lj = lines[j]
            if not lj.strip():
                continue
            lind = len(lj) - len(lj.lstrip(' \t'))
            if lind < len(ind) or (lind > len(ind) and any(j in load_lines[v] for v, _ in group)):
                ok = False
                break
        if not ok:
            continue
        q = f'{w}_q'
        # the row index straight from the byte offset (uam keeps `(x >> 2u) >> 2u` as two shifts)
        inserts.setdefault(last, []).append(f'{ind}uvec4 {q} = g_DkAddressWindow4._m0[{expr[:-len(" >> 2u")]} >> 4u];')
        for n, (v, _) in enumerate(group):
            replace[v] = f'{q}.{"xyzw"[n]}'
        rows += 1
    if not rows:
        return text
    out = []
    for i, ln in enumerate(lines):
        if any(v in replace for v in re.findall(r'g_DkAddressWindow\._m0\[(_\d+)\]', ln)):
            ln = re.sub(r'g_DkAddressWindow\._m0\[(_\d+)\]',
                        lambda mm: replace.get(mm.group(1), mm.group(0)), ln)
        out.append(ln)
        out.extend(inserts.get(i, []))
    text = text[:a] + '\n'.join(out) + text[b:]
    decl = re.search(r'\} g_DkAddressWindow;\n', text)
    if not decl:
        return text
    return text[:decl.end()] + '\n' + AW4_DECL + text[decl.end():]


# ---------------------------------------------------------------------------------------------------------------------
# pass: skinonce — a fur mesh skinned once a frame, its shells read the skinned rows (2026-10-20, constant 913, A/B)

# Without the constant (the key off) the shader is its old text, main and all (the same DKSH bytes): DK_SKIN_ONCE 0.
SKIN_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_913\n#define SPIRV_CROSS_CONSTANT_ID_913 0u\n#define DK_SKIN_ONCE 0\n'
             '#else\n#define DK_SKIN_ONCE 1\n#endif\n'
             '#if DK_SKIN_ONCE\nconst uint g_banjoSkinOnce = SPIRV_CROSS_CONSTANT_ID_913;\n'
             'layout(binding = 13, std430) buffer type_DkSkinCache\n{\n    vec4 _m0[];\n} g_DkSkinCache;\n#endif\n')
_SKIN_LIST_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'skinonce_shaders.txt')
# The last bone's accumulation of one skinned matrix row: vec4 _R = mix(_P, (<row> * <weights>.wwww) + _P, _C);
SKIN_ROW_RE = re.compile(r'^    vec4 (_\d+) = mix\((_\d+), \((uintBitsToFloat\(.*\)) \* (in_var_\w+)\.wwww\) \+ \2, (_\d+)\);$',
                         re.M)
_IDENT_RE = re.compile(r'\b(_\d+\w*)\b')  # _152, and the aw4 pass's _152_q


def _skin_list():
    try:
        return {ln.split('#')[0].strip().upper() for ln in open(_SKIN_LIST_PATH, encoding='utf-8')
                if ln.split('#')[0].strip()}
    except OSError:
        return set()


_SKIN = _skin_list()


def pass_skinonce(text, name=None):
    """The fur's vertex shaders (tools/skinonce_shaders.txt) skin the same mesh once a shell: 12 or more draws of each
    part a frame, each loading 12 bone rows and blending them (about 300 of the ~470 instructions). With constant 913
    = 1 (banjo_deko3d_skin_once; 0, the default, folds the new code away) the three skinned matrix rows come from a
    storage buffer (binding 13, three vec4 a vertex at gl_VertexID * 3) where the draw's SharedConstants word v[84].z
    (pad_1352[0]) is 2, and are computed and also written there where it is 1 (the part's first draw of the frame,
    render/draw.cpp). Everything the rows need and nothing else needs (their backward slice in main) moves into the
    branch that computes them; the code after them is the same text either way, reading the same values: the rows are
    the select results the original computes, stored and loaded as they are (bit for bit)."""
    if name is None or name.upper() not in _SKIN or 'SPIRV_CROSS_CONSTANT_ID_913' in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    rows = list(SKIN_ROW_RE.finditer(body))
    if len(rows) < 3:
        return text
    rows = rows[-3:]
    # three consecutive lines with one condition
    if rows[0].group(5) != rows[1].group(5) or rows[1].group(5) != rows[2].group(5):
        return text
    if body[rows[0].end():rows[1].start()].strip() or body[rows[1].end():rows[2].start()].strip():
        return text
    row_vars = [m.group(1) for m in rows]
    stmts = _statements(body)
    if stmts is None:
        return text
    first_row = next((k for k, (s, e) in enumerate(stmts) if s == rows[0].start() + 4), None)
    if first_row is None:
        return text
    before = stmts[:first_row]
    after = stmts[first_row + 3:]

    def defs_uses(s):
        t = body[s[0]:s[1]]
        m = re.match(r'(?:\w+ )?(_\d+\w*)(?:\.[xyzw]+)?\s*=[^=]', t)
        uses = set(_IDENT_RE.findall(t))
        if m and not t.startswith(('if', 'for', 'while', 'do', '{')):
            d = {m.group(1)}
            # a whole-variable definition does not read its old value
            if re.match(r'\w+ _\d+\w*\s*=', t) or re.match(r'_\d+\w*\s*=', t):
                uses_rhs = set(_IDENT_RE.findall(t[t.index('=') + 1:]))
                return d, uses_rhs
            return d, uses
        m2 = re.match(r'\w+ (_\d+\w*);$', t)
        if m2:
            return {m2.group(1)}, set()
        # a compound statement: every variable it names, both ways
        return uses, uses

    info = [defs_uses(s) for s in before]
    row_text = [body[s[0]:s[1]] for s in stmts[first_row:first_row + 3]]
    need = set()
    for t in row_text:
        need |= set(_IDENT_RE.findall(t[t.index('=') + 1:]))
    in_slice = [False] * len(before)
    for k in range(len(before) - 1, -1, -1):
        d, u = info[k]
        if d & need:
            in_slice[k] = True
            need |= u
    # used outside the slice (by the statements after the rows, or the rest before them): stays where it is
    outside = set()
    for s in after:
        outside |= set(_IDENT_RE.findall(body[s[0]:s[1]]))
    for k in range(len(before)):
        if not in_slice[k]:
            outside |= info[k][1]
    movable = list(in_slice)
    changed = True
    while changed:
        changed = False
        for k in range(len(before)):
            if movable[k] and (info[k][0] & outside):
                movable[k] = False
                outside |= info[k][1]
                changed = True
    # the rows are read after (that is the point), never written again
    if not any(movable) or any(re.match(rf'{v}(?:\.[xyzw]+)?\s*=[^=]', body[s[0]:s[1]]) for v in row_vars
                               for s in after):
        return text
    kept = [body[s[0]:s[1]] for k, s in enumerate(before) if not movable[k]]
    moved = [body[s[0]:s[1]] for k, s in enumerate(before) if movable[k]]
    # The renderer reuses rows between draws with the same shared constants, vertex data and fetch data
    # (render/draw.cpp FurSkinLocked): the skinning may read nothing else (not the float constants, where the shell
    # offset is, nor textures or the instance; gl_VertexID is the same vertex for vertex in the draws that share rows).
    slice_text = '\n'.join(body[s[0]:s[1]] for k, s in enumerate(before) if in_slice[k]) + '\n'.join(row_text)
    if re.search(r'g_UboVertex|texture|texelFetch|gl_InstanceID', slice_text):
        return text
    # Of the shared constants only the vertex-fetch part, which the renderer's key compares (FurSkinLocked:
    # booleans v[32-33], fetch data and slots v[35-60], tessellation and bound fetches v[65-81], flt_max v[83].w).
    for v, c in re.findall(r'g_UboShared\.v\[(\d+)u?\]\.([xyzw])', slice_text):
        v = int(v)
        if not (32 <= v <= 33 or 35 <= v <= 60 or 65 <= v <= 81 or (v == 83 and c == 'w')):
            return text
    if re.search(r'g_UboShared\.v\[[^\]]*[^\du\]][^\]]*\]', slice_text):  # an indexed read: unknown words
        return text
    ind = '        '
    out = []
    out += ['    ' + t for t in kept]
    out.append(f'    vec4 {row_vars[0]};')
    out.append(f'    vec4 {row_vars[1]};')
    out.append(f'    vec4 {row_vars[2]};')
    out.append('    if (g_banjoSkinOnce != 0u && g_UboShared.v[84u].z == 2u)')
    out.append('    {')
    out.append(f'{ind}uint dk_skin = uint(gl_VertexID) * 3u;')
    for i, v in enumerate(row_vars):
        out.append(f'{ind}{v} = g_DkSkinCache._m0[dk_skin + {i}u];')
    out.append('    }')
    out.append('    else')
    out.append('    {')
    for t in moved:
        out += [ind + ln.lstrip(' ') if j == 0 else '    ' + ln for j, ln in enumerate(t.split('\n'))]
    for t in row_text:
        out.append(ind + t[len('vec4 '):])
    out.append(f'{ind}if (g_banjoSkinOnce != 0u && g_UboShared.v[84u].z == 1u)')
    out.append(f'{ind}{{')
    out.append(f'{ind}    uint dk_skin = uint(gl_VertexID) * 3u;')
    for i, v in enumerate(row_vars):
        out.append(f'{ind}    g_DkSkinCache._m0[dk_skin + {i}u] = {v};')
    out.append(f'{ind}}}')
    out.append('    }')
    out += ['    ' + body[s[0]:s[1]] for s in after]
    new_body = '\n#if DK_SKIN_ONCE\n' + '\n'.join(out) + '\n#else' + body.rstrip(' ') + '#endif\n'
    text = text[:a] + new_body + text[b:]
    # the storage binding: the stages' usage mask (plume binds the slots it names)
    text = re.sub(r'(// banjo-dk ubo=0x[0-9a-f]+ ssbo=0x)([0-9a-f]+)',
                  lambda m: m.group(1) + format(int(m.group(2), 16) | (1 << 13), 'x'), text, count=1)
    return insert_before_main(text, SKIN_DECL)


# Port 419 (sleeping-dogs-nx's 9 slots): fetches 0-8, rows 66-74 (constants 920-923, then 980-984).
FETCH_WORDS = ['g_UboShared.v[%du].w' % (66 + k) for k in range(9)]


def pass_fetchspec(text):
    """banjo-nx (banjo_gpu_fetch_spec, 2026-10-31; vivapinata-nx 2026-11-03): the type words of the first four bound fetches
    (SharedConstants.bound_fetch[k][3], rows 66-69: the format in bits 0-5, signed in bit 8, integer in bit 9) as
    specialization constants 920-923, each the word + 1 (0: read at run time). render/pipeline.cpp gives them to a
    tessellated draw's pipeline from its key (render/draw.cpp FetchSpecWords, the draw's own words): the generic fetch's
    switch over fifteen formats becomes one format's decode."""
    if 'g_DkAddressWindow' not in text or not any(w in text for w in FETCH_WORDS):
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    decl = ''
    for k, word in enumerate(FETCH_WORDS):
        if word not in body:
            continue
        body = body.replace(word, 'DK_FETCH_TYPE%d' % k)
        c = (920 + k) if k < 4 else (980 + k - 4)  # port 419
        decl += (f'#ifndef SPIRV_CROSS_CONSTANT_ID_{c}\n#define SPIRV_CROSS_CONSTANT_ID_{c} 0u\n#endif\n'
                 f'const uint g_banjoFetchType{k} = SPIRV_CROSS_CONSTANT_ID_{c};\n'
                 f'#define DK_FETCH_TYPE{k} ((g_banjoFetchType{k} != 0u) ? (g_banjoFetchType{k} - 1u) : {word})\n')
    return insert_before_main(text[:a] + body + text[b:], decl)


# ---------------------------------------------------------------------------------------------------------------------
# pass: samplerk — a fetch through the sampler after its fetch constant's (Xenos' sampler index + k) reads its signs and
# gamma from the sampler word itself (vivapinata-nx, 2026-11-12, the shader round)
# The translator writes a tfetch that names sampler index + k (the game's grass shell, PS 0F8483A3, samples fetch
# constant 2 through `s2_SamplerDescriptorIndex + 1`) as `uint _a = g_UboShared.v[24u].z + 1u;` and takes the signs and
# gamma from _a: `(_a >> 16u) & 15u`, `(_a >> 13u) & 7u`. Neither plainfetch nor fetchconv knows that form, so those
# fetches kept their sign, gamma and exponent block in every variant (the grass shell: 226 instructions and 25 GPRs with
# it, 80 and 12 without). On deko3d a sampler word is (slot << 20) | gamma << 16 | biased << 13 (render/draw.cpp
# SamplerWord and BindingWords): its bits 0-12 are always 0, so adding k < 2^13 never carries into bit 13 and the two
# fields of word + k are the word's own. Each such field read becomes the word's, the form both passes after it know.
# Same values for every word the renderer writes; deko3d only (these passes are deko3d's).

_SK_DEF = re.compile(r'^\s*uint (_\d+) = (g_UboShared\.v\[(2[4-9]|3[01])u\]\.[xyzw]) \+ (\d+)u;$', re.M)
# dmc_devil-nx (e3cbf45e, pass_samplerk: "upgraded plainfetch/fetchconv/samplerk for DmC's 3 shift/mask forms"): newer
# SPIRV-Cross output reads the fields unmasked (`uint _b = _a >> 16u;`, the mask on a later line), which asura-nx's forms
# of plainfetch and fetchconv know (their raw reads, with the use checks) but this pass did not, so those fetches kept
# their blocks. The unmasked read becomes the word's own unmasked read: (word + k) >> 13 or >> 16 is word >> 13 or >> 16
# for the same reason as above (bits 0-12 of the word 0, k < 2^13), so the same value, bits above the field included (the
# port wrote the masked form there, which drops them). DMC_GLSL_SAMPLERK_RAW=0: the masked form alone, as before.
SAMPLERK_RAW = os.environ.get('DMC_GLSL_SAMPLERK_RAW', '1') != '0'


def pass_samplerk(text):
    if not _SK_DEF.search(text):
        return text
    for m in list(_SK_DEF.finditer(text)):
        name, word, k = m.group(1), m.group(2), int(m.group(4))
        if not 0 < k < (1 << 13):
            continue
        for shift, mask in (('16u', '15u'), ('13u', '7u'), ('5u', '255u')):  # port 569: the integer range's field
            # 2026-11-12 (A/B 150): each rewritten line after a marker line (SK_MARK), by which plainfetch and fetchconv
            # make their folding of it depend on constant 975 (VIVAROUND_DECL)
            text = re.sub(r'^([ \t]*)(uint _\d+ = )\(' + re.escape(name) + r' >> ' + shift + r'\) & ' + mask + ';$',
                          lambda mm: f'{mm.group(1)}{SK_MARK}\n{mm.group(1)}{mm.group(2)}({word} >> {shift}) & {mask};',
                          text, flags=re.M)
            if SAMPLERK_RAW:  # dmc_devil-nx: the unmasked read, as the word's
                text = re.sub(r'^([ \t]*)(uint _\d+ = )' + re.escape(name) + r' >> ' + shift + ';$',
                              lambda mm: f'{mm.group(1)}{SK_MARK}\n{mm.group(1)}{mm.group(2)}{word} >> {shift};',
                              text, flags=re.M)
    return text


# vivapinata-nx (2026-11-12, A/B 150, render/draw.cpp vivapinata_shader_round): constant 975, 1 by default: the shader
# round's passes act; 0 (the A/B's off half): their code does what it did before them, so one run measures them.
SK_MARK = '// dk-samplerk'
VIVAROUND_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_975\n#define SPIRV_CROSS_CONSTANT_ID_975 1u\n#endif\n'
                  'const bool g_vivaRound = SPIRV_CROSS_CONSTANT_ID_975 != 0u;\n')


def with_viva_round(text):
    return text if 'SPIRV_CROSS_CONSTANT_ID_975' in text else insert_globals(text, VIVAROUND_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: plainfetch — a fetch's sign, gamma and exponent code dropped where the draw's fetch words have none
# (sasrt-nx, 2026-11-08, the GPU round after its move to the ultimate base: sasrt_gpu_plain_fetches, constant 926;
# renut-ultimate port 44, measured by rr6-nx the same day: with the ultimate renderer its pixel shaders were about 120
# instructions heavier per fetch and the race drew 3.2 ms a frame more on the GPU. The mask: render/draw.cpp
# PlainFetchMask)

PLAINFETCH_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_926\n#define SPIRV_CROSS_CONSTANT_ID_926 0u\n#endif\n'
                   'const uint g_sasrtPlainFetch = SPIRV_CROSS_CONSTANT_ID_926;\n')
_PFB_COND = r'(?:!\(\((_\d+) \| (_\d+)\) != 0u\)|(_\d+))'
_PFB_BLOCK = re.compile(r'bool (_\d+);\s*if \(' + _PFB_COND + r'\)\s*\{\s*\1 = (_\d+) != 0;\s*\}\s*else\s*\{\s*\1 = true;\s*\}')
_PFB_NOT = r'bool {v} = !\(\((_\d+) \| (_\d+)\) != 0u\);'
_PFB_SIGNS = r'uint {v} = \(g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 16u\) & 15u;'
_PFB_GAMMA = r'uint {v} = \(g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 13u\) & 7u;'
_PFB_EXP = r'int {v} = int\(g_UboShared\.v\[(\d+)u\]\.([xyzw]) << 6u\) >> 26;'


def _pfb_byte(m):
    return int(m.group(1)) * 16 + 'xyzw'.index(m.group(2)) * 4


def _pass_plainfetch_base(text):
    """Renut's texture fetches apply Xenos' per-fetch-constant signs and gamma (SharedConstants.sampler_indices bits
    13-19: v[24 + r / 4]) and the exponent adjust (texture_indices bits 20-25: v[r / 4] for a 2D fetch) to the texel in
    a block that runs only when the fetch constant has any; for every other fetch the block is skipped and the texel is
    used as it is. The block is a uniform branch, but its temporaries count in the shader's registers (the race's
    G-buffer shader 33 GPRs with them, 28 without; the final pass 42 and 31). Constant 926, bit r: the draw's words for
    fetch constant r have none of the three (render/draw.cpp PlainFetchMask), so the block's condition is false at
    compile time and uam drops it. Its default 0 leaves every block as it was. Same pixels: the condition was false for
    that draw anyway."""
    if 'SPIRV_CROSS_CONSTANT_ID_926' in text or '>> 16u) & 15u;' not in text:
        return text
    is_vertex = re.search(r'\bgl_Position\b', text) is not None  # vivapinata-nx (2026-11-12): vertex shaders too
    edits = []
    for m in _PFB_BLOCK.finditer(text):
        b, x, y, p, e = m.group(1), m.group(2), m.group(3), m.group(4), m.group(5)
        if p:
            mn = re.search(_PFB_NOT.format(v=re.escape(p)), text)
            if not mn:
                continue
            x, y = mn.group(1), mn.group(2)
        ms = re.search(_PFB_SIGNS.format(v=re.escape(x)), text)
        mg = re.search(_PFB_GAMMA.format(v=re.escape(y)), text)
        me = re.search(_PFB_EXP.format(v=re.escape(e)), text)
        if not (ms and mg and me):
            continue
        sb, gb, eb = _pfb_byte(ms), _pfb_byte(mg), _pfb_byte(me)
        r = (sb - 384) // 4
        # the words of one fetch constant r: sampler_indices[r] (bytes 384-511) for both, texture_indices[d][r] (d the
        # fetch's dimension, bytes 0-383) for the exponent
        if sb != gb or not 384 <= sb < 512 or eb >= 384 or eb % 128 != 4 * r:
            continue
        # vivapinata-nx (2026-11-12, A/B 150): a samplerk read (its line after SK_MARK) skips its block only with 975
        gate = f'((g_sasrtPlainFetch >> {r}u) & 1u) == 0u'
        # 2026-11-12: and every fetch of a vertex shader (926 says the vertex shader's fetches too only since the shader
        # round, render/draw.cpp SasrtPlainFetchMask's vs_entry)
        if text[:ms.start()].rstrip().endswith(SK_MARK) or is_vertex:
            gate = f'(!g_vivaRound || {gate})'
        edits.append((m.end(), f'\n    {b} = {b} && {gate};'))
    if not edits:
        return text
    for at, code in reversed(edits):
        text = text[:at] + code + text[at:]
    text = insert_globals(text, PLAINFETCH_DECL)
    return with_viva_round(text) if '(!g_vivaRound || ' in text else text


# asura-nx: the pass the PASSES list runs: the forms above (ASURA_GLSL_FETCH_FORMS unset or 1), or the base's (0).
_pass_plainfetch_forms = pass_plainfetch


def pass_plainfetch(text):
    return (_pass_plainfetch_forms if FETCH_FORMS else _pass_plainfetch_base)(text)


# ---------------------------------------------------------------------------------------------------------------------
# pass: vskill — a vertex kill as the GPU does it: only a primitive whose vertices are all killed goes (constant 914)
# vivapinata-nx (2026-11-03, 6eecb25a), ported into renut-ultimate.

VSKILL_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_914\n#define SPIRV_CROSS_CONSTANT_ID_914 0u\n#endif\n'
               'const uint g_banjoVsKillAnd = SPIRV_CROSS_CONSTANT_ID_914;\n')
VSKILL_NAN_RE = re.compile(r'^(\s*)gl_Position = (mix\((\w+), vec4\(uintBitsToFloat\(0x7fc00000u /\* nan \*/\)\), '
                           r'bvec4\((\w+)\)\));$', re.M)


# ---------------------------------------------------------------------------------------------------------------------
# pass: expwin - sasrt-nx (2026-11-08, sasrt_gpu_export_window_ubo; the fourth GPU round, the 33 ms goal): Renut's
# memexport writes each exported value into the first of the draw's four export windows that holds its address, a loop
# over `uvec4 _N[4] = uvec4[](g_UboShared.v[61u], ... v[64u])` indexed by the loop counter. A local array indexed at run
# time lives in local memory: SASRT's skinning export shader (three exports a vertex) kept 192 bytes a thread there, and
# its draws cost ~180 ns a vertex on the console (8.5 ms a race frame, measured by drawing every export twice). With
# constant 944 = 1 each use `_N[i]` reads the constant buffer itself, `g_UboShared.v[61u + min(i, 3u)]`: the same four
# words (i < 4 wherever the loop reads them; the min only bounds an index the loop never makes), no local memory.
# 944 = 0 (default) expands every use back to `_N[i]` and keeps the array: the code is the same as without this pass.
EXPWIN_RE = re.compile(r'^([ \t]*)uvec4 (_\d+)\[4\] = uvec4\[\]\(g_UboShared\.v\[(\d+)u\], g_UboShared\.v\[(\d+)u\], '
                       r'g_UboShared\.v\[(\d+)u\], g_UboShared\.v\[(\d+)u\]\);$', re.M)
EXPWIN_DECL = '#ifndef SPIRV_CROSS_CONSTANT_ID_944\n#define SPIRV_CROSS_CONSTANT_ID_944 0u\n#endif\n'


def pass_expwin(text):
    if 'SPIRV_CROSS_CONSTANT_ID_944' in text or 'uvec4[](g_UboShared.v[' not in text:
        return text
    done = 0
    for m in list(EXPWIN_RE.finditer(text)):
        indent, name = m.group(1), m.group(2)
        regs = [int(m.group(k)) for k in range(3, 7)]
        if regs != list(range(regs[0], regs[0] + 4)):
            continue
        uses = re.findall(r'(?<![\w.])' + re.escape(name) + r'\b', text)
        indexed = re.findall(r'(?<![\w.])' + re.escape(name) + r'\[_\d+\]', text)
        if len(uses) != len(indexed) + 1:  # the declaration, then only `_N[_M]` reads
            continue
        decl = m.group(0)
        if text.count(decl) != 1:
            continue
        text = text.replace(decl, f'#if SPIRV_CROSS_CONSTANT_ID_944 != 0u\n'
                                  f'#define DKW{name}(i) g_UboShared.v[{regs[0]}u + min((i), 3u)]\n'
                                  f'#else\n{decl}\n#define DKW{name}(i) {name}[i]\n#endif')
        text = re.sub(r'(?<![\w.])' + re.escape(name) + r'\[(_\d+)\]', f'DKW{name}(\\1)', text)
        done += 1
    return insert_globals(text, EXPWIN_DECL) if done else text


# ---------------------------------------------------------------------------------------------------------------------
# pass: expparts - sasrt-nx (2026-11-09, sasrt_gpu_exp_export_parts; the fourth GPU round): an EXPERIMENT that changes
# pixels, to find what makes a memexport vertex shader cost ~150 ns a vertex on the console. Constant 945 (0 by default:
# the code exactly as before): bit 0 its export stores skipped (the values still computed), bit 1 its bone-row loads from
# the address window replaced by a constant-buffer word, bit 2 its vertex inputs replaced by zero, bit 3 no export
# store at all (the export work then compiles away), bit 4 the position (2, 2, 2, 1): outside the view volume.
EXPPARTS_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_945\n#define SPIRV_CROSS_CONSTANT_ID_945 0u\n#endif\n'
                 'const uint g_sasrtExpParts = SPIRV_CROSS_CONSTANT_ID_945;\n')
EXPPARTS_STORE_RE = re.compile(r'^(\s*)(g_DkMemExport\._m0\[.+\]) = (_\d+);$', re.M)
EXPPARTS_IN_RE = re.compile(r'^layout\(location = \d+\) in (\w+) (in_var_\w+);$', re.M)


def pass_expparts(text):
    if 'SPIRV_CROSS_CONSTANT_ID_945' in text or 'g_DkMemExport._m0[' not in text:
        return text
    text = EXPPARTS_STORE_RE.sub(lambda m: f'{m.group(1)}if ((g_sasrtExpParts & 8u) == 0u && ((g_sasrtExpParts & 1u) == 0u || '
                                           f'{m.group(3)} == 2654435769u)) {{ {m.group(2)} = {m.group(3)}; }}', text)
    key = 'g_DkAddressWindow4._m0['
    out, at = [], 0
    while True:
        k = text.find(key, at)
        if k < 0:
            out.append(text[at:])
            break
        depth, j = 1, k + len(key)
        while depth:
            depth += {'[': 1, ']': -1}.get(text[j], 0)
            j += 1
        out.append(text[at:k])
        out.append(f'(((g_sasrtExpParts & 2u) != 0u) ? g_UboShared.v[1u] : {text[k:j]})')
        at = j
    text = ''.join(out)
    text = re.sub(r'^(\s*)gl_Position = (_\d+);$', lambda m: f'{m.group(1)}gl_Position = ((g_sasrtExpParts & 16u) != 0u) ? '
                  f'vec4(2.0, 2.0, 2.0, 1.0) : {m.group(2)};', text, flags=re.M)
    ins = EXPPARTS_IN_RE.findall(text)
    span = main_span(text)
    if ins and span:
        a, b = span
        body = text[a:b]
        for ty, name in ins:
            body = re.sub(r'(?<![\w.])' + name + r'\b', 'dkx_' + name, body)
        decl = ''.join(f'\n    {ty} dkx_{name} = ((g_sasrtExpParts & 4u) != 0u) ? {ty}(0.0) : {name};' for ty, name in ins)
        body = decl + body  # main_span's body starts after main's brace
        text = text[:a] + body + text[b:]
    return insert_globals(text, EXPPARTS_DECL)


def pass_vskill(text, stage=None):
    """vivapinata-nx (2026-11-03): the XDK's vertex kill (oPts.z) drops a primitive only when all its vertices are killed
    (PA_CL_CLIP_CNTL.vtx_kill_or off; the SDK's translators do the same). XenosRecomp's SPIR-V has only the NaN position,
    which drops any primitive with one killed vertex: Viva Pinata's ground layers kill vertices where a layer is absent, so
    each layer lost a row of cells at its border and ended in hard steps, unlike D3D12's cull distance. deko3d has neither
    cull distances nor a clip distance enable, so with constant 914 = 1 the vertex shader keeps its position and passes
    its kill flag at location 30 (renut-ultimate: 26 in vivapinata-nx, where the point size is now: the 25 interpolators
    are 0-24, then the point coordinate and size), and the pixel shader discards as its first statement where the flag interpolates to 1:
    only inside a primitive with all three killed. render/pipeline.cpp gives both stages 914 when the vertex shader
    declares it and the pipeline has a pixel shader; otherwise (0, depth-only draws) the NaN as before. The location's
    line has a leading space: it is not one of the varyings that constants 905 and 906 cover. This pass comes last:
    the earlier ones' discard tests must not see this one's."""
    span = main_span(text)
    if not span:
        return text
    # Port 635 (nier-nx 2f6dd967): the stage the caller knows; a vertex shader that writes no position (NieR has some)
    # was taken for a pixel shader and given the pixel shader's discard (no build). Without a stage: from the text, as
    # before.
    if (stage == 'vert') if stage else 'gl_Position' in text:
        if 'gl_Position' not in text or not VSKILL_NAN_RE.search(text):
            return text

        def write(m):
            i = m.group(1)
            return (f'{i}if (g_banjoVsKillAnd != 0u)\n{i}{{\n{i}    gl_Position = {m.group(3)};\n'
                    f'{i}    dk_kill_v = {m.group(4)} ? 1.0 : 0.0;\n{i}}}\n{i}else\n{i}{{\n'
                    f'{i}    gl_Position = {m.group(2)};\n{i}}}')
        text = VSKILL_NAN_RE.sub(write, text)
        return insert_before_main(text, VSKILL_DECL + ' layout(location = 30) out float dk_kill_v;\n')
    m = re.search(r'\nvoid main\(\)\n\{\n', text)
    if not m:
        return text
    text = (text[:m.end()] + '    if (g_banjoVsKillAnd != 0u)\n    {\n        if (dk_kill_v >= 0.9999)\n        {\n'
            '            discard;\n        }\n    }\n' + text[m.end():])
    return insert_before_main(text, VSKILL_DECL + ' layout(location = 30) in float dk_kill_v;\n')


# ---------------------------------------------------------------------------------------------------------------------
# pass: vsepi — the vertex shaders' epilogue tests as constants of the draw (sasrt-nx, 2026-11-08, the third GPU round:
# sasrt_gpu_vs_screen_space_spec, sasrt_gpu_vs_depth_remap_spec, constant 932)

VSEPI_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_932\n#define SPIRV_CROSS_CONSTANT_ID_932 0u\n#endif\n'
              'const uint g_sasrtVsEpi = SPIRV_CROSS_CONSTANT_ID_932;\n')
VSEPI_SCREEN = 'if (g_UboShared.v[60u].z != 0u)'
VSEPI_REMAP_VAR = re.compile(r'float (_\d+) = uintBitsToFloat\(g_UboShared\.v\[94u\]\.x\);')


def pass_vsepi(text):
    """Every vertex shader ends with Renut's screen-space branch (SharedConstants.screen_space, v[60].z: positions in
    pixels, mapped to clip space by the shader with the scale and offset it then reads) and the depth remap branch
    (depth_remap[0], v[94].x, never set on deko3d). Constant 932 (render/draw.cpp SasrtSpecWordsOf): bit 0 set, bit 1 is
    the screen-space test's answer; bit 2 set, bit 3 the remap test's. Its default 0 leaves both tests as they were.
    The draw's own answer: same pixels."""
    if 'SPIRV_CROSS_CONSTANT_ID_932' in text or text.count(VSEPI_SCREEN) != 1:
        return text
    text = text.replace(VSEPI_SCREEN, 'if (((g_sasrtVsEpi & 1u) != 0u) ? ((g_sasrtVsEpi & 2u) != 0u) : '
                                      '(g_UboShared.v[60u].z != 0u))')
    m = VSEPI_REMAP_VAR.search(text)
    if m:
        test = f'if ({m.group(1)} != 0.0)'
        if text.count(test) == 1:
            text = text.replace(test, f'if (((g_sasrtVsEpi & 4u) != 0u) ? ((g_sasrtVsEpi & 8u) != 0u) : '
                                      f'({m.group(1)} != 0.0))')
    return insert_globals(text, VSEPI_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: stack3d — a 3D fetch's stacked / layer filter / Z wrap tests as constants of the draw (sasrt-nx, 2026-11-08, the
# third GPU round: sasrt_gpu_stacked_3d_spec, sasrt_gpu_stacked_filter_spec, constants 934-936)

STACK3D_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_934\n#define SPIRV_CROSS_CONSTANT_ID_934 0u\n#endif\n'
                'const uint g_sasrtStack3d = SPIRV_CROSS_CONSTANT_ID_934;\n'
                '#ifndef SPIRV_CROSS_CONSTANT_ID_935\n#define SPIRV_CROSS_CONSTANT_ID_935 0u\n#endif\n'
                'const uint g_sasrtStackLinear = SPIRV_CROSS_CONSTANT_ID_935;\n'
                '#ifndef SPIRV_CROSS_CONSTANT_ID_936\n#define SPIRV_CROSS_CONSTANT_ID_936 0u\n#endif\n'
                'const uint g_sasrtStackWrap = SPIRV_CROSS_CONSTANT_ID_936;\n')
STACK3D_TEST = re.compile(r'\(g_UboShared\.v\[(\d+)u\]\.([xyzw]) & (2147483648u|1073741824u|536870912u)\) != 0u')
STACK3D_CONST = {'2147483648u': 'g_sasrtStack3d', '1073741824u': 'g_sasrtStackLinear', '536870912u': 'g_sasrtStackWrap'}


def pass_stack3d(text):
    """Renut's 3D fetch (tfetchStacked) tests the draw's 3D texture word (SharedConstants.texture_indices[1][r]: bytes
    128-255, v[8]-v[15]) at run time: bit 31 a stacked texture (a 2D array: two fetches and a blend between layers, with
    its layer count queried) or a volume texture, bit 30 the filter between layers, bit 29 the Z wrap. Constants 934,
    935, 936 (render/draw.cpp SasrtSpecWordsOf): bit 31 set, bit r is that bit of fetch constant r's word for the draw;
    the test becomes that constant and uam drops the path not taken. Their default 0 leaves the tests as they were.
    The draw's own answer: same pixels."""
    if 'SPIRV_CROSS_CONSTANT_ID_934' in text:
        return text

    def sub(m):
        byte = int(m.group(1)) * 16 + 'xyzw'.index(m.group(2)) * 4
        if not 128 <= byte < 256:
            return m.group(0)
        r = (byte - 128) // 4
        c = STACK3D_CONST[m.group(3)]
        return f'((({c} >> 31u) != 0u) ? ((({c} >> {r}u) & 1u) != 0u) : ({m.group(0)}))'

    new = STACK3D_TEST.sub(sub, text)
    if new == text:
        return text
    return insert_globals(new, STACK3D_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: fetchendian — a vertex fetch by address's byte order as constants of the draw (sasrt-nx, 2026-11-08, the third
# GPU round: sasrt_gpu_fetch_endian_spec, constants 937-939). Renut's translator output: any port's.

FETCHENDIAN_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_937\n#define SPIRV_CROSS_CONSTANT_ID_937 0u\n#endif\n'
                    'const uint g_sasrtEndianSet = SPIRV_CROSS_CONSTANT_ID_937;\n'
                    '#ifndef SPIRV_CROSS_CONSTANT_ID_938\n#define SPIRV_CROSS_CONSTANT_ID_938 0u\n#endif\n'
                    'const uint g_sasrtEndianLo = SPIRV_CROSS_CONSTANT_ID_938;\n'
                    '#ifndef SPIRV_CROSS_CONSTANT_ID_939\n#define SPIRV_CROSS_CONSTANT_ID_939 0u\n#endif\n'
                    'const uint g_sasrtEndianHi = SPIRV_CROSS_CONSTANT_ID_939;\n')
FETCHENDIAN_RE = re.compile(r'\b(uint _\d+ = )(g_UboShared\.v\[(\d+)u\]\.([xyzw]) & 3u);')


def pass_fetchendian(text):
    """Renut's vfetchMemory reads a fetch slot's word (SharedConstants.vertex_fetch_slots[64 + i], bytes 832-959: its copy
    offset, and its byte order in bits 0-1) and swaps each fetched word all four ways, picking one by the order at run
    time: the race's skinning exports fetch 64 words a vertex so. Constant 937 (render/draw.cpp SasrtSpecWordsOf): bit i
    set: slot 64 + i's order is two bits of 938 (i < 16) or 939; the order becomes that constant and uam keeps one swap a
    word. Its default 0 leaves the order read at run time. The draw's own order: same values."""
    if 'SPIRV_CROSS_CONSTANT_ID_937' in text or 'g_DkAddressWindow' not in text:
        return text

    def sub(m):
        byte = int(m.group(3)) * 16 + 'xyzw'.index(m.group(4)) * 4
        if not 832 <= byte < 960:
            return m.group(0)
        i = (byte - 832) // 4
        word = 'g_sasrtEndianLo' if i < 16 else 'g_sasrtEndianHi'
        return (f'{m.group(1)}(((g_sasrtEndianSet >> {i}u) & 1u) != 0u) ? (({word} >> {2 * (i % 16)}u) & 3u) : '
                f'({m.group(2)});')

    new = FETCHENDIAN_RE.sub(sub, text)
    if new == text:
        return text
    return insert_globals(new, FETCHENDIAN_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: vfetch — a vertex shader's bound fetches (vfetchBound: an input the declaration places) with their layout, byte
# order and type as constants of the draw (ssasr-nx, 2026-11-30, the shader census: A/B 308-311)
# Renut's bound fetch k (SharedConstants.bound_fetch[k], rows 66 + k: x the fetch index 64-95, y the element's offset and
# z the stream's stride in dwords, w the D3D type) reads at run time, per vertex: the fetch slot's word
# (vertex_fetch_slots[x], a uvec4 picked by a computed index: four constant-buffer loads and a select chain), its byte
# order (the word's bits 0-1, which pick one of four swaps of every fetched word), the address from x / y / z (a 32-bit
# multiply), and for k > 3 the type (a switch over fifteen formats; banjo's fetchspec gives k < 4 constants 920-923).
# The race's 52 memory-fetch vertex shaders have 223 such sites. Constant 1361 + k (render/draw.cpp BoundSpecWords):
#   bit 5 set: the fetch index is 64 + bits 0-4 (A/B 308)
#   bit 6 set: the offset is bits 8-15 and the stride bits 16-23 (A/B 309)
#   bit 7 set: the slot's byte order is bits 24-25 (A/B 310)
#   bit 27 set (with bit 7): the order's three selects of each fetched word as `c ? a : b` (A/B 315): uam's front end
#     folds a ternary on a constant but not dk_sel's mix on one, and its byte-move pass then left the dead selects of
#     the swap's byte selector (7 instructions a shader); dk_selk picks the form by the bit, so the off half is as before
# and constant 1380 + k (k 9-15; 4-8: port 419's 980-984, port 461) the type word + 1 (A/B 311), as 920-923 are. 0 (the default): read at run time. The
# draw's own words: the same values. Constant 1377 bit 0 (A/B 314): the word the host vertex index lacks of the guest's
# (SharedConstants.tessellation[3], `uint(gl_VertexID) + v[65].w`) is 0 in this draw, as it is in most.
_VF_SITE = re.compile(r'uint (_\d+) = 576u \+ \(g_UboShared\.v\[(\d+)u\]\.x \* 4u\);')


def pass_vfetch(text):
    """Bound fetch k's fetch index, offset and stride, its slot's byte order (constant 1361 + k) and, for k 4-15, its type
    word (1380 + k) as constants of the draw, and the host vertex index's offset when it is 0 (1377 bit 0); 0 reads them
    at run time as before. Vertex shaders only."""
    if 'g_ssasrBF' in text or 'g_ssasrVsFlags' in text or (
            '576u + (g_UboShared.v[' not in text and 'uint(gl_VertexID) + g_UboShared.v[65u].w' not in text):
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    used, types = set(), set()
    selk = False
    for m in list(_VF_SITE.finditer(body)):
        k = int(m.group(2)) - 66
        if not 0 <= k < 16:
            continue
        used.add(k)
        var = m.group(1)
        hi = re.search(r'uint (_\d+) = ' + re.escape(var) + r' >> 4u;', body)
        lo = re.search(r'uint (_\d+) = \(' + re.escape(var) + r' >> 2u\) & 3u;', body)
        if hi and lo:
            pick = f'dk_pick_uvec4(g_UboShared.v[{hi.group(1)}], uint({lo.group(1)})) & 3u'
            known = f'(((g_ssasrBF{k} & 128u) != 0u) ? ((g_ssasrBF{k} >> 24u) & 3u) : ({pick}))'
            body = body.replace(pick, known)
            # this site's order variable and the three bools made from it: their selects through dk_selk (bit 27)
            mo = re.search(r'uint (_\d+) = ' + re.escape(known) + ';', body)
            if mo:
                for bv in re.findall(r'bool (_\d+) = ' + mo.group(1) + r' == [123]u;', body):
                    body = body.replace(f'dk_sel({bv}, ', f'dk_selk(((g_ssasrBF{k} & 134217728u) != 0u), {bv}, ')
                    selk = True
    for k in sorted(used):
        row = 66 + k
        body = body.replace(f'g_UboShared.v[{row}u].x', f'DK_BF_IDX{k}')
        body = body.replace(f'g_UboShared.v[{row}u].y', f'DK_BF_OFF{k}')
        body = body.replace(f'g_UboShared.v[{row}u].z', f'DK_BF_STRIDE{k}')
    for k in range(4, 16):
        word = f'g_UboShared.v[{66 + k}u].w'
        if word in body:
            body = body.replace(word, f'DK_FETCH_TYPE{k}')
            types.add(k)
    base = 'uint(gl_VertexID) + g_UboShared.v[65u].w'
    vbase = base in body
    if vbase:
        body = body.replace(base, 'uint(gl_VertexID) + (((g_ssasrVsFlags & 1u) != 0u) ? 0u : g_UboShared.v[65u].w)')
    if not used and not types and not vbase:
        return text
    decl = ''
    if vbase:
        decl += ('#ifndef SPIRV_CROSS_CONSTANT_ID_1377\n#define SPIRV_CROSS_CONSTANT_ID_1377 0u\n#endif\n'
                 'const uint g_ssasrVsFlags = SPIRV_CROSS_CONSTANT_ID_1377;\n')
    if selk:
        decl += ('uint dk_selk(bool fold, bool c, uint a, uint b) { return fold ? (c ? a : b) : mix(b, a, c); }\n')
    for k in sorted(used):
        row = 66 + k
        decl += (f'#ifndef SPIRV_CROSS_CONSTANT_ID_{1361 + k}\n#define SPIRV_CROSS_CONSTANT_ID_{1361 + k} 0u\n#endif\n'
                 f'const uint g_ssasrBF{k} = SPIRV_CROSS_CONSTANT_ID_{1361 + k};\n'
                 f'#define DK_BF_IDX{k} (((g_ssasrBF{k} & 32u) != 0u) ? (64u + (g_ssasrBF{k} & 31u)) : '
                 f'g_UboShared.v[{row}u].x)\n'
                 f'#define DK_BF_OFF{k} (((g_ssasrBF{k} & 64u) != 0u) ? ((g_ssasrBF{k} >> 8u) & 255u) : '
                 f'g_UboShared.v[{row}u].y)\n'
                 f'#define DK_BF_STRIDE{k} (((g_ssasrBF{k} & 64u) != 0u) ? ((g_ssasrBF{k} >> 16u) & 255u) : '
                 f'g_UboShared.v[{row}u].z)\n')
    for k in sorted(types):
        # port 461 (the ultimate base): fetches 4-8 take port 419's ids (980-984, pass fetchspec's), 9-15 1389-1395, so
        # each fetch's type has one id whichever pass made it (render/pipeline.cpp gives fetch_types_hi so)
        c = (980 + k - 4) if k < 9 else (1380 + k)
        decl += (f'#ifndef SPIRV_CROSS_CONSTANT_ID_{c}\n#define SPIRV_CROSS_CONSTANT_ID_{c} 0u\n#endif\n'
                 f'const uint g_ssasrFetchType{k} = SPIRV_CROSS_CONSTANT_ID_{c};\n'
                 f'#define DK_FETCH_TYPE{k} ((g_ssasrFetchType{k} != 0u) ? (g_ssasrFetchType{k} - 1u) : '
                 f'g_UboShared.v[{66 + k}u].w)\n')
    return insert_before_main(text[:a] + body + text[b:], decl)


# ---------------------------------------------------------------------------------------------------------------------
# pass: expfmt — a memexport's address register's z word (its format) as constants of the draw (sasrt-nx, 2026-11-08, the
# third GPU round: sasrt_gpu_export_format_spec, constants 940-943). Renut's translator output: any port's.

EXPFMT_DECL = ''.join(f'#ifndef SPIRV_CROSS_CONSTANT_ID_{c}\n#define SPIRV_CROSS_CONSTANT_ID_{c} 0u\n#endif\n'
                      f'const uint {n} = SPIRV_CROSS_CONSTANT_ID_{c};\n'
                      for c, n in ((940, 'g_sasrtExpSet'), (941, 'g_sasrtExpZ0'), (942, 'g_sasrtExpZ1'),
                                   (943, 'g_sasrtExpZ2')))
EXPFMT_RE = re.compile(r'vec4 (_\d+) = \(([^;\n]+) \* vec4\(0\.0, 1\.0, 0\.0, 0\.0\)\) \+ '
                       r'g_UboVertex\.v\[(\d+)u\]\.xyzw;')
# Port 1144 (cars2-nx, 2026-12-26): the product kept by the compiler in a variable of its own, where a shader exports to two
# streams by one index; any index expression, not only a variable (_expfmt_factor); and the registers past c31, whose bits in 940 count from 32 times constant 946 (render/export_words.h;
# only declared by a shader that has one).
EXPFMT_INDEX_RE = re.compile(r'vec4 (_\d+) = ([^;\n]+) \* vec4\(0\.0, 1\.0, 0\.0, 0\.0\);')
EXPFMT_SUM_RE = re.compile(r'vec4 (_\d+) = (_\d+) \+ g_UboVertex\.v\[(\d+)u\]\.xyzw;')
EXPFMT_BANK_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_946\n#define SPIRV_CROSS_CONSTANT_ID_946 0u\n#endif\n'
                    'const uint g_renutExpBank = SPIRV_CROSS_CONSTANT_ID_946;\n')


def _expfmt_factor(x):
    """Whether x stands as one factor before a `*`: no sum, comparison or choice outside its brackets."""
    depth = 0
    for k, c in enumerate(x):
        depth += (c in '([') - (c in ')]')
        if depth < 0 or (depth == 0 and c in '+-?:<>=&|^%/,' and k > 0):
            return False
    return depth == 0


def pass_expfmt(text):
    """Renut's memexport: the export address register eA is a float constant c<N> plus the index (`vec4 _A = (i * vec4(0,
    1, 0, 0)) + c<N>`), and every eM write packs its value by the format in eA.z (`floatBitsToUint(_A.z)`: bits 8-13, the
    number flags 16-18) through a switch over the formats and a loop over the components with arrays indexed at run time
    (local memory). Constant 940 (render/draw.cpp SasrtSpecWordsOf): bit N set: c<N>'s z word for the draw (as its
    constant buffer has it; zero or a normal float) is 941, 942 or 943 by N's order among the set bits, and that word
    replaces the read of eA.z: the same bits, since eA.z = i * 0 + c<N>.z is c<N>.z exactly for a finite index i (an
    export happens only for an index in its window), and uam folds the pack to the draw's format. Its default 0 leaves
    eA.z read at run time. Port 1144: N past 31 too (bit N % 32 while constant 946 is N / 32)."""
    if 'SPIRV_CROSS_CONSTANT_ID_940' in text or 'vec4(0.0, 1.0, 0.0, 0.0)' not in text:
        return text
    regs = {m.group(1): int(m.group(3)) for m in EXPFMT_RE.finditer(text) if _expfmt_factor(m.group(2))}
    index = {m.group(1) for m in EXPFMT_INDEX_RE.finditer(text) if _expfmt_factor(m.group(2))}
    regs.update({m.group(1): int(m.group(3)) for m in EXPFMT_SUM_RE.finditer(text) if m.group(2) in index})
    regs = {a: n for a, n in regs.items() if n % 32 < 31 and n < 256}
    if not regs:
        return text
    banks = any(n > 31 for n in regs.values())

    def sub(m):
        n = regs.get(m.group(1))
        if n is None:
            return m.group(0)
        bank, n = divmod(n, 32)
        rank = f'bitCount(g_sasrtExpSet & {(1 << n) - 1}u)'
        pick = f'(({rank} == 0) ? g_sasrtExpZ0 : (({rank} == 1) ? g_sasrtExpZ1 : g_sasrtExpZ2))'
        here = f' && (g_renutExpBank == {bank}u)' if banks else ''
        return f'((((g_sasrtExpSet >> {n}u) & 1u) != 0u{here}) ? {pick} : {m.group(0)})'

    new = re.sub(r'floatBitsToUint\((_\d+)\.z\)', sub, text)
    if new == text:
        return text
    return insert_globals(new, EXPFMT_DECL + (EXPFMT_BANK_DECL if banks else ''))


# ---------------------------------------------------------------------------------------------------------------------
# pass: expflat - port 1143 (cars2-nx, Bizzero's 6dbd283d0, 2026-12-26; rewritten for the base): Renut's memexport (shader_common.h
# memExport) without loops. Each eM write ran three: the components packed one after another by the format's widths, the four
# export windows searched, the words stored; over arrays indexed at run time (local memory), each loop left by breaks, for every
# exported value. Cars 2's skinning shaders export 4 to 6 values a vertex. The same tests, words and addresses in straight-line
# code; with the format a constant of the draw (pass expfmt) uam folds it to that one packing. The same words at the same
# addresses in the same order: tools/tests/expflat_test.py runs both texts on random inputs. A block is only replaced where it is
# known to be memExport's own (_expflat_block below); a shader with one that is not keeps its text. RENUT_GLSL_OFF=expflat leaves
# the pass out. After it pass expwin (constant 944) has no window array left to read around in these shaders.
EXPFLAT_FN = """uint dkExpSwap(uint v, uint endian)
{
    if (endian == 2u)
        return (v >> 24u) | ((v >> 8u) & 65280u) | ((v << 8u) & 16711680u) | (v << 24u);
    if (endian == 1u)
        return ((v >> 8u) & 16711935u) | ((v << 8u) & 4278255360u);
    return (endian == 3u) ? ((v >> 16u) | (v << 16u)) : v;
}
uint dkExpHalves(float a, float b) { return packHalf2x16(vec2(a, 0.0)) | (packHalf2x16(vec2(b, 0.0)) << 16u); }
uint dkExpPart(float v, uint width, bool isSigned, bool isInteger)
{
    uint mask = (1u << width) - 1u;
    if (!isInteger)
        v = roundEven((isSigned ? clamp(v, -1.0, 1.0) : clamp(v, 0.0, 1.0)) * float(isSigned ? (mask >> 1u) : mask));
    return uint(int(v)) & mask;
}
uint dkExpWord(float v, bool isSigned, bool isInteger)
{
    if (isInteger)
        return isSigned ? uint(int(v)) : uint(max(v, 0.0));
    return isSigned ? uint(int(clamp(v, -1.0, 1.0) * 2147483648.0)) : uint(clamp(v, 0.0, 1.0) * 4294967296.0);
}
void dkExport(vec4 eA, uint info, vec4 v, uint element)
{
    float first = eA.y - 8388608.0;
    float count = eA.w - 8388608.0;
    uint index = uint(first) + element;
    uint format = (info >> 8u) & 63u;
    uint endian = info & 7u;
    bool isSigned = (info & 65536u) != 0u;
    bool isInteger = (info & 131072u) != 0u;
    uint dwords = 0u;
    uint w0 = 0u;
    uint w1 = 0u;
    uint w2 = 0u;
    uint w3 = 0u;
    if (format >= 36u && format <= 38u)
    {
        dwords = 1u << (format - 36u);
        w0 = floatBitsToUint(v.x);
        w1 = floatBitsToUint(v.y);
        w2 = floatBitsToUint(v.z);
        w3 = floatBitsToUint(v.w);
    }
    else if (format >= 33u && format <= 35u)
    {
        dwords = 1u << (format - 33u);
        w0 = dkExpWord(v.x, isSigned, isInteger);
        w1 = dkExpWord(v.y, isSigned, isInteger);
        w2 = dkExpWord(v.z, isSigned, isInteger);
        w3 = dkExpWord(v.w, isSigned, isInteger);
    }
    else if (format == 31u || format == 32u)
    {
        dwords = format - 30u;
        w0 = dkExpHalves(v.x, v.y);
        w1 = dkExpHalves(v.z, v.w);
    }
    else if (format == 25u || format == 26u)
    {
        dwords = format - 24u;
        w0 = dkExpPart(v.x, 16u, isSigned, isInteger) | (dkExpPart(v.y, 16u, isSigned, isInteger) << 16u);
        w1 = dkExpPart(v.z, 16u, isSigned, isInteger) | (dkExpPart(v.w, 16u, isSigned, isInteger) << 16u);
    }
    else if (format == 6u)
    {
        dwords = 1u;
        w0 = dkExpPart(v.x, 8u, isSigned, isInteger) | (dkExpPart(v.y, 8u, isSigned, isInteger) << 8u) |
             (dkExpPart(v.z, 8u, isSigned, isInteger) << 16u) | (dkExpPart(v.w, 8u, isSigned, isInteger) << 24u);
    }
    else if (format == 7u)
    {
        dwords = 1u;
        w0 = dkExpPart(v.x, 10u, isSigned, isInteger) | (dkExpPart(v.y, 10u, isSigned, isInteger) << 10u) |
             (dkExpPart(v.z, 10u, isSigned, isInteger) << 20u) | (dkExpPart(v.w, 2u, isSigned, isInteger) << 30u);
    }
    uint bytes = dwords * 4u;
    uint address = ((floatBitsToUint(eA.x) & 1073741823u) * 4u) + (index * bytes);
    uint past = address + bytes;
    uvec4 s0 = g_UboShared.v[@0u];
    uvec4 s1 = g_UboShared.v[@1u];
    uvec4 s2 = g_UboShared.v[@2u];
    uvec4 s3 = g_UboShared.v[@3u];
    bool in0 = address >= s0.x && past <= (s0.x + s0.y);
    bool in1 = address >= s1.x && past <= (s1.x + s1.y);
    bool in2 = address >= s2.x && past <= (s2.x + s2.y);
    bool in3 = address >= s3.x && past <= (s3.x + s3.y);
    if (first >= 0.0 && count >= 0.0 && index < uint(count) && dwords != 0u && endian <= 3u && (in0 || in1 || in2 || in3))
    {
        uint at = address + (in0 ? (s0.z - s0.x) : (in1 ? (s1.z - s1.x) : (in2 ? (s2.z - s2.x) : (s3.z - s3.x))));
        uint _1 = dkExpSwap(w0, endian);
        g_DkMemExport._m0[at >> 2u] = _1;
        if (dwords > 1u)
        {
            uint _2 = dkExpSwap(w1, endian);
            g_DkMemExport._m0[(at + 4u) >> 2u] = _2;
        }
        if (dwords > 2u)
        {
            uint _3 = dkExpSwap(w2, endian);
            uint _4 = dkExpSwap(w3, endian);
            g_DkMemExport._m0[(at + 8u) >> 2u] = _3;
            g_DkMemExport._m0[(at + 12u) >> 2u] = _4;
        }
    }
}
"""
EXPFLAT_INDEX_RE = re.compile(r'\n%suint (_\d+) = uint\(([^;\n]+?)\)(?: \+ (\d+)u)?;\n\s*if \(\1 >= uint\(([^;\n]+)\)\)')
EXPFLAT_WINDOWS_RE = re.compile(r'uvec4\[\]\(g_UboShared\.v\[(\d+)u\], g_UboShared\.v\[(\d+)u\], '
                                r'g_UboShared\.v\[(\d+)u\], g_UboShared\.v\[(\d+)u\]\)')
EXPFLAT_SET_RE = re.compile(r'(?<![\w.])([A-Za-z_]\w*)((?:\.\w+|\[[^;\n=]*\])*) (?:[|+]|<<|>>)?= ')
# memExportElement's formats, each a case (or, after pass switchif, an ==) of its two switches, and numbers only memExport has.
EXPFLAT_FORMATS = ['25', '26', '31', '32', '33', '34', '35', '36', '37', '38', '6', '7']
EXPFLAT_ONCE = ('2147483648.0', '4294967296.0', '65280u', '16711680u', '16711935u', '4278255360u', '1073741823u')


def _expflat_block(block, indent, body):
    """(ea, info, value, element, windows, the variables it sets) of one inlined memExport, or None if anything in it is not
    as memExport writes it: then it may do something else as well."""
    pad = re.escape(indent + '    ')
    index = re.findall(EXPFLAT_INDEX_RE.pattern % pad, block)
    value = re.findall(r'\n' + pad + r'vec4 _\d+ = ([^;\n]+);', block)
    info = re.findall(r'\n' + pad + r'uint (_\d+) = ([^;\n]*floatBitsToUint\((_\d+)\.z\)[^;\n]*);', block)
    windows = EXPFLAT_WINDOWS_RE.findall(block)
    if [len(x) for x in (index, value, info, windows)] != [1, 1, 1, 1] or block.count('g_DkMemExport') != 1:
        return None
    (at, first, element, count), (word, info, ea), windows = index[0], info[0], [int(w) for w in windows[0]]

    def is_(name, expr):  # the expression itself, or a variable of main set once, to it
        return name == expr or (re.fullmatch(r'_\d+', name) and
                                re.findall(r'(?<![\w.])' + name + r'(?:\.\w+|\[[^\]\n]*\])? (?:[|+]|<<|>>)?= ([^;\n]+);', body) == [expr])
    if windows != list(range(windows[0], windows[0] + 4)) or not is_(first, f'{ea}.y - 8388608.0') or \
            not is_(count, f'{ea}.w - 8388608.0') or f'((floatBitsToUint({ea}.x) & 1073741823u) * 4u) + ({at} * ' not in block:
        return None
    formats = re.findall(r'uint (_\d+) = \(' + word + r' >> 8u\) & 63u;', block)
    if len(formats) != 1 or f'({word} >> 16u) & 7u' not in block or f'({word} & 7u) > 3u' not in block:
        return None
    labels = re.findall(r'\bcase (\d+)u:|\b' + formats[0] + r' == (\d+)u\b', block)
    if sorted(a or b for a, b in labels) != EXPFLAT_FORMATS or any(block.count(n) != 1 for n in EXPFLAT_ONCE):
        return None
    names = {m.group(1) for m in EXPFLAT_SET_RE.finditer(block)} - {'g_DkMemExport'}
    if ea in names or not all(re.fullmatch(r'_\d+', n) for n in names) or \
            re.search(r'\b(?:discard|return|gl_\w+|\w*barrier|image\w+|atomic\w+)\b', block):
        return None
    return ea, info, value[0], int(element or 0), windows, names


def pass_expflat(text):
    """Every inlined memExport of main (a `do { ... } while(false);` around one store to g_DkMemExport, at any depth) as a call
    of dkExport: all of them, or the text as it is."""
    span = main_span(text)
    if not span or 'g_DkMemExport._m0[' not in text or 'dkExport' in text:
        return text
    body = text[span[0]:span[1]]
    stores = body.count('g_DkMemExport._m0[')
    if text.count('g_DkMemExport._m0[') != stores:
        return text
    out, at, done, windows, names = [], 0, 0, None, set()
    for store in [m.start() for m in re.finditer(r'g_DkMemExport\._m0\[', body)]:
        # The block around it: the last `do` before it whose own end is after it and that sets an index from eA.
        found = None
        for m in re.finditer(r'\n([ \t]*)do\n\1\{', body[at:store]):
            start, indent = at + m.start(), m.group(1)
            end = body.find(f'\n{indent}}} while(false);', start)
            if end > store:
                found = found if (b := _expflat_block(body[start:end], indent, body)) is None else (start, end, indent, b)
        if found is None:
            return text
        start, end, indent, (ea, info, value, element, regs, sets) = found
        if windows not in (None, regs):
            return text
        windows = regs
        names |= sets
        out += [body[at:start], f'\n{indent}dkExport({ea}, {info}, {value}, {element}u);']
        at = end + len(f'\n{indent}}} while(false);')
        done += 1
    out.append(body[at:])
    new = ''.join(out)
    # What the blocks set (each keeps its predecessor's address tests) may be left declared, not read.
    for name in names:
        declared = len(re.findall(r'\n[ \t]*\w+ ' + name + r';', new))
        if len(re.findall(r'(?<![\w.])' + name + r'\b', new)) != declared:
            return text
    if done != stores:
        return text
    fn = re.sub(r'@(\d)', lambda m: str(windows[0] + int(m.group(1))), EXPFLAT_FN)
    return insert_before_main(text[:span[0]] + new + text[span[1]:], fn)


# ---------------------------------------------------------------------------------------------------------------------
# pass: nofxaa — sasrt-nx (2026-11-08, sasrt_smaa_replaces_fxaa, the user's request): the game's FXAA pass (pixel shader
# 6C215354C35798B8, 1152x544, between the composite and the final 1280x720 pass) as a copy of its centre sample under
# constant 930 (0 by default: FXAA as before); banjo-nx's SMAA then runs on its target (banjo_renut_smaa_after_ps).

NOFXAA_PS = {'6C215354C35798B8'}
NOFXAA_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_930\n#define SPIRV_CROSS_CONSTANT_ID_930 0u\n#endif\n'
               'const uint g_sasrtNoFxaa = SPIRV_CROSS_CONSTANT_ID_930;\n')
NOFXAA_OUT = '    vec4 _1234 = mix(_1230, _1231, bvec4(!_509));'


# sasrt-nx (2026-12-03): the variables by their shapes, not their numbers: the 12-02 regeneration (base port 504)
# renumbered them (_277 -> _279, _1234 -> _1236) and the pass matched nothing, so the game's whole FXAA ran before SMAA
# again (0.95 ms a frame on the console, Carrier Zone). The centre sample: the variable the first branch of main sets
# to the first textureLod of texture b0 at TEXCOORD0 in its else (the fetch without its sign / exponent code); the
# result: the one `vec4 _N = mix(_A, _B, bvec4(!_C));`.
NOFXAA_OUT_RE = re.compile(r'^    vec4 (_\d+) = mix\((_\d+), (_\d+), bvec4\(!(_\d+)\)\);$', re.M)
NOFXAA_FETCH_RE = re.compile(r'^    vec4 (_\d+) = (?:textureLod\(dk_tex_b0, DK_IN_in_var_TEXCOORD0\.xy, 0\.0\)|texture\(dk_tex_b0, DK_IN_in_var_TEXCOORD0\.xy\));$', re.M)


def pass_nofxaa(text, name=None):
    """FXAA 360's result is its centre sample (the first fetch with its sign / exponent code) where it finds no edge,
    the blend of its edge samples where it does; with 930 = 1 the result is the centre sample everywhere, and uam
    drops the edge search. Only for the shader it was read from."""
    if not name or name.upper() not in NOFXAA_PS or 'g_sasrtNoFxaa' in text:
        return text
    outs = NOFXAA_OUT_RE.findall(text)
    fetch = NOFXAA_FETCH_RE.search(text)
    if len(outs) != 1 or not fetch:
        return text
    centre = re.search(r'^\s+(_\d+) = ' + re.escape(fetch.group(1)) + r';$', text, re.M)
    if not centre or ('vec4 ' + centre.group(1) + ';') not in text:
        return text
    out, a, b, c = outs[0]
    line = f'    vec4 {out} = mix({a}, {b}, bvec4(!{c}));'
    new = f'    vec4 {out} = (g_sasrtNoFxaa != 0u) ? {centre.group(1)} : mix({a}, {b}, bvec4(!{c}));'
    text = text.replace(line, new)
    return insert_before_main(text, NOFXAA_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: clipspec — sasrt-nx (2026-11-08, sasrt_gpu_clip_spec; the second GPU round): the vertex shader's user clip
# distance under constant 929 (1 by default: written, as before)

CLIPSPEC_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_929\n#define SPIRV_CROSS_CONSTANT_ID_929 1u\n#endif\n'
                 'const uint g_sasrtUserClip = SPIRV_CROSS_CONSTANT_ID_929;\n')
CLIPSPEC_RE = re.compile(r'^(\s*)(gl_ClipDistance\[0u?\]\s*=[^;]*;)$', re.M)


def pass_clipspec(text):
    """Every vertex shader writes gl_ClipDistance[0] = dot(position, user clip plane 0) (rr6-nx / vivapinata-nx: the
    plane, or zeros: a distance of 0 clips nothing). Under `g_sasrtUserClip != 0u`, constant 929: render/pipeline.cpp
    gives 0 to the pipelines of draws without a plane (PipelineKey::reserved bit 3 clear), and plume_deko3d switches the
    hardware clip slot off for those (SET_USER_CLIP_ENABLE 0): no dot product and no clip test a vertex. A distance never
    read, or read back, is left alone."""
    if len(re.findall(r'\bgl_ClipDistance\b', text)) != 2 or len(CLIPSPEC_RE.findall(text)) != 1:
        return text  # the declaration and one write, or a form not handled
    text = CLIPSPEC_RE.sub(lambda m: f'{m.group(1)}if (g_sasrtUserClip != 0u) {{ {m.group(2)} }}', text)
    return insert_before_main(text, CLIPSPEC_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: invariant — `invariant gl_Position;` in every vertex shader (dishonored-nx, 2026-10-30, its dishonored_vs_invariant;
# renut-ultimate port 100)
# Unreal Engine 3 draws a depth pass, then colour passes with the depth test GEQUAL and no depth bias, each with a vertex
# shader of its own. uam compiled each one's position arithmetic its own way (fused or not), so at a silhouette one
# shader covered a pixel the other did not, and the pixel kept the clear and the later additive passes: bright,
# object-coloured edges in Dishonored. The Xenos gives the same position to shaders that compute it the same way;
# `invariant` makes uam do so too. dishonored-nx inserted the line when a shader was loaded; here the package holds it.
def pass_invariant(text):
    if 'invariant gl_Position' in text or not re.search(r'\bgl_Position\b', text):
        return text
    return insert_globals(text, 'invariant gl_Position;')


# ---------------------------------------------------------------------------------------------------------------------
# pass: clamp7e3 — a 7e3 target's output clamped to the 7e3 range (dishonored-nx, 2026-10-31, dishonored_renut_clamp_7e3;
# renut-ultimate port 106, constant 990)
# The Xenos stores a 2_10_10_10_FLOAT colour (7e3: 3-bit exponent, 7-bit mantissa, no sign) clamped to 0..31.875 and its
# 2-bit alpha to 0..1; Renut's host target is 16-bit float, which keeps a negative value or one far above the range (in
# Dishonored: negative light passes made black walls, over-range highlights a washed-out frame). Constant 990 is a mask of
# colour targets (render/draw.cpp sets bit i for a 7e3 target i with exponent bias 0): each such output is clamped, NaN
# to 0, at every exit from main (after everything else writes it). 0 (default): nothing changes.
CLAMP7E3_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_990\n#define SPIRV_CROSS_CONSTANT_ID_990 0u\n#endif\n'
                 'const uint g_ult7e3 = SPIRV_CROSS_CONSTANT_ID_990;\n')
CLAMP7E3_FN = ('vec4 dk_clamp7e3(vec4 c)\n{\n    c = mix(c, vec4(0.0), isnan(c));\n'
               '    return vec4(clamp(c.xyz, vec3(0.0), vec3(31.875)), clamp(c.w, 0.0, 1.0));\n}\n\n')


def pass_clamp7e3(text):
    if 'SPIRV_CROSS_CONSTANT_ID_990' in text:
        return text
    outs = re.findall(r'layout\(location = (\d)\) out vec4 (out_var_SV_Target\d+)\s*;', text)
    outs = [(int(i), name) for i, name in outs if int(i) < 4]
    span = main_span(text)
    if not outs or not span:
        return text
    a, b = span
    body = text[a:b]
    code = ''.join(f'if (((g_ult7e3 >> {i}u) & 1u) != 0u) {{ {name} = dk_clamp7e3({name}); }} ' for i, name in outs)
    body = re.sub(r'(?<![\w.])return;', lambda m: '{ ' + code + 'return; }', body)
    body = body.rstrip() + '\n    ' + code.rstrip() + '\n'
    text = text[:a] + body + text[b:]
    return insert_globals(insert_before_main(text, CLAMP7E3_FN), CLAMP7E3_DECL)


# ---------------------------------------------------------------------------------------------------------------------
# pass: logrsqabs — wrap log2(...) and inversesqrt(...) operands in abs(...) to prevent NaN on negative inputs

_LOG_RSQ_RE = re.compile(r'\b(log2|inversesqrt)\(')


def _wrap_log_rsq_abs(s):
    out = []
    i = 0
    n = len(s)
    while i < n:
        m = _LOG_RSQ_RE.search(s, i)
        if not m:
            out.append(s[i:])
            break
        open_i = m.end() - 1
        close_i = matching(s, open_i, '(', ')')
        if close_i < 0:
            out.append(s[i:])
            break
        out.append(s[i:open_i + 1])
        inner = _wrap_log_rsq_abs(s[open_i + 1:close_i])
        stripped = inner.lstrip()
        if stripped.startswith('abs(') and matching(stripped, 3, '(', ')') == len(stripped.rstrip()) - 1:
            out.append(inner)
        else:
            out.append(f'abs({inner})')
        out.append(')')
        i = close_i + 1
    return ''.join(out)


def pass_logrsqabs(text):
    """Wrap log2(x) and inversesqrt(x) operands in abs(x) when not already wrapped in abs(...), matching D3D9 LOG/RSQ.
    asura-nx's; off unless ASURA_LOG_RSQ_ABS=1 (the same switch as XenosRecomp's): the text as before."""
    if os.environ.get('ASURA_LOG_RSQ_ABS') != '1':
        return text
    if 'log2(' not in text and 'inversesqrt(' not in text:
        return text
    return map_main(text, _wrap_log_rsq_abs)


# ---------------------------------------------------------------------------------------------------------------------
# pass: twinsel — a tile's constants by the pixel's row, for one draw over both predicated tiles (2026-11-23)

_TWIN_LIST_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'twinsel_shaders.txt')


def _twin_list():
    out = {}
    try:
        for ln in open(_TWIN_LIST_PATH, encoding='utf-8'):
            parts = ln.split('#')[0].split()
            if len(parts) >= 2:
                out[parts[0].upper()] = [int(p) for p in parts[1:2]]
    except OSError:
        pass
    return out


_TWIN = _twin_list()


def pass_twinsel(text, name=None):
    """N&B draws its sea (sub_82386BF8) once per predicated tile: the same tessellated draw twice in a row, each cut to
    its tile's rows, the pixel shader's constants differing in one register (c222: which tile's screen remap), so the
    vertex and tessellation work runs twice (banjo_renut_diag_tile_twins, 2026-11-23). render/draw.cpp
    (banjo_renut_tile_twin_merge) draws such a pair once over both tiles' rows; the listed pixel shaders
    (tools/twinsel_shaders.txt: the hash and the register that differs) then read the listed register from the
    shared block's tail for the pixels of the lower tile: v[94].z (SharedConstants::pad_1512[0]) holds the first host row
    of the lower tile's scissor, v[95] that tile's value of the register (the bits its own draw would have uploaded) and
    v[96] its pixel shader bools (v[33], SharedConstants::booleans[4-7]: the sea's twins differ in PixelShaderB[0] too,
    banjo_renut_diag_tile_twins' second run), every read of v[33] taken through the same choice. A pixel's centre is at its row + 0.5 (gl_FragCoord, the upper-left origin the shaders' VPOS
    uses), so the row is the lower tile's exactly when gl_FragCoord.y >= that first row: the pixels its own scissor kept.
    Every other draw leaves v[94].z at 0: the register as before. A shader with a relative read of the float constants
    (one that could reach a listed register) is left as it was."""
    regs = _TWIN.get(name.upper()) if name else None
    if not regs or 'dk_twin_lower' in text:
        return text
    # gl_FragCoord read already: the shader may read the pixel position (VPOS, which has the tile's corner,
    # SharedConstants::pixel_origin, taken off: one tile's alone), so it is not one for both tiles.
    if re.search(r'g_UboPixel\.v\[(?!\d+u\])', text) or 'gl_FragCoord' in text:
        return text
    header = re.search(r'^// banjo-dk ([^\n]*)$', text, re.M)
    if not header or ' twin=' in header.group(0):
        return text
    span = main_span(text)
    if not span:
        return text
    start, end = span
    for r in regs:
        token = f'g_UboPixel.v[{r}u]'
        if token in text[:start] or token in text[end:]:
            return text
    body = text[start:end]
    decl = ('\n    float dk_twin_split = uintBitsToFloat(g_UboShared.v[94u].z);\n'
            '    bool dk_twin_lower = (dk_twin_split != 0.0) && (gl_FragCoord.y >= dk_twin_split);')
    for k, r in enumerate(regs):
        token = f'g_UboPixel.v[{r}u]'
        if token not in body:
            continue
        body = body.replace(token, f'dk_twin_c{k}')
        decl += f'\n    vec4 dk_twin_c{k} = dk_twin_lower ? uintBitsToFloat(g_UboShared.v[{95 + k}u]) : {token};'
    if 'dk_twin_c' not in body:
        return text
    if 'g_UboShared.v[33u]' in body:
        body = body.replace('g_UboShared.v[33u]', 'dk_twin_b')
        decl += '\n    uvec4 dk_twin_b = dk_twin_lower ? g_UboShared.v[96u] : g_UboShared.v[33u];'
    used = [r for k, r in enumerate(regs) if f'dk_twin_c{k}' in body]
    # main_span's start is right after the body's opening brace: the declarations first.
    text = text[:start] + decl + body + text[end:]
    # The banjo-dk line says which registers the lower tile's values replace (plume_deko3d parseUsage: twin=R[,R]),
    # the shared block (UBO binding 2) in its UBO mask: a draw is merged only for a pixel shader that says so.
    line = header.group(0)
    ubo = re.search(r'ubo=(0x[0-9a-fA-F]+)', line)
    new_line = line
    if ubo:
        new_line = new_line.replace(ubo.group(0), 'ubo=0x%x' % (int(ubo.group(1), 16) | 0x4), 1)
    new_line += ' twin=' + ','.join(str(r) for r in used)
    return text.replace(line, new_line, 1)


# ---------------------------------------------------------------------------------------------------------------------
# pass: fixed16bias — 16-bit fixed-point targets (k_16_16 / k_16_16_16_16, g_banjoTargetBiasRgb == 2u) clamp to -32..32

_F16_RGB_RE = re.compile(r'^([ \t]*)vec3 (_\d+) = ([^\n;]+ \* _\d+);$', re.M)
_F16_ALP1_RE = re.compile(r'^([ \t]*_\d+\.w = )clamp\((_\d+\.w \* _\d+), 0\.0, 1\.0\);$', re.M)
_F16_ALP2_RE = re.compile(
    r'^([ \t]*float (_\d+) = _\d+\.w;\s*\n[ \t]*float (_\d+) = \2 \* _\d+;\s*\n[ \t]*float _\d+ = )clamp\(\3, 0\.0, 1\.0\);$',
    re.M)


def pass_fixed16bias(text):
    """When constant 927 == 2 (k_16_16 / k_16_16_16_16 target with ColorExpBias), clamp biased RGB and alpha outputs to [-32, 32] instead of [0, 1] alpha.
    asura-nx's; with the runtime key asura_renut_fixed16_bias. Off unless ASURA_GLSL_FIXED16_BIAS=1 when the package is
    made: the shaders' text stays as before (927 is never 2 with the key off)."""
    if os.environ.get('ASURA_GLSL_FIXED16_BIAS') != '1':
        return text
    if 'g_banjoTargetBiasRgb' not in text or 'g_banjoTargetBias & 63u' not in text:
        return text
    out = []
    pos = 0
    for m in re.finditer(r'g_banjoTargetBias & 63u;', text):
        start = m.start()
        if start < pos:
            continue
        end = len(text)
        for marker in ('g_banjoOutputTrim', 'out_var_SV_Target'):
            k = text.find(marker, start)
            if k >= 0 and k < end:
                end = k
        nxt = text.find('g_banjoTargetBias & 63u;', m.end())
        if nxt >= 0 and nxt < end:
            end = nxt
        sec = text[start:end]
        sec = _F16_RGB_RE.sub(
            lambda r: f'{r.group(1)}vec3 {r.group(2)} = (g_banjoTargetBiasRgb == 2u) ? clamp({r.group(3)}, vec3(-32.0), vec3(32.0)) : ({r.group(3)});',
            sec, count=1)
        if _F16_ALP1_RE.search(sec):
            sec = _F16_ALP1_RE.sub(
                r'\1clamp(\2, (g_banjoTargetBiasRgb == 2u) ? -32.0 : 0.0, (g_banjoTargetBiasRgb == 2u) ? 32.0 : 1.0);',
                sec, count=1)
        else:
            sec = _F16_ALP2_RE.sub(
                r'\1clamp(\3, (g_banjoTargetBiasRgb == 2u) ? -32.0 : 0.0, (g_banjoTargetBiasRgb == 2u) ? 32.0 : 1.0);',
                sec, count=1)
        out.append(text[pos:start])
        out.append(sec)
        pos = end
    out.append(text[pos:])
    return ''.join(out)


def pass_rcpzero(text):
    """S4ep2-XBLA-nx (github.com/FurryLilManChild/S4ep2-XBLA-nx, GPL-3.0; its ab828155 of 2026-11-22, after its 0.5.1,
    "Waterfalls: 1 / TEXCOORD4.w gives 0 when w is 0"): the clamped reciprocal of interpolator 4's w gives 0 when that w
    is exactly 0. Ten of Sonic 4 Episode II's pixel shaders (the Sylvania waterfall ps 9CFCC719BEABDA2A among them) take
    it of a w their vertex shaders export as constant 0 (vs ED95786BD862EBB5: oT4.yzw = 0): the clamp made it FLT_MAX,
    the refraction's v coordinate saturated and every waterfall pixel read the screen's bottom row. The tester's Xbox 360
    photos of the same spot show the scene behind the water at its own height ("waterfall fixed!" on the console with
    the pass). Any other w gives what it gave before. Which Xenos rule makes the console's term vanish (the opcode the
    clamp came from) is not established, so this is that game's form, not a translator fix.
    Off unless S4EP2_GLSL_RCPZERO=1 when the package is made: every shader's text as before (no DKSH re-key)."""
    if os.environ.get('S4EP2_GLSL_RCPZERO') != '1':
        return text
    return re.sub(r'clamp\(1\.0 / (DK_IN_in_var_TEXCOORD4)\.w, (_\d+), (_\d+)\)',
                  r'((\1.w == 0.0) ? 0.0 : clamp(1.0 / \1.w, \2, \3))', text)


# ---------------------------------------------------------------------------------------------------------------------
# pass: logclamp - port 1228 (the exact half of fh1-nx's fltclamp, KazekiKitten, 2026-12-26). The other half, clamp(inversesqrt(abs(x)),
# -FLT_MAX, FLT_MAX) as min(.., FLT_MAX), is not exact and stays out: for a NaN the clamp gives -FLT_MAX, the min +FLT_MAX.

def _saturated(expr):
    """Whether expr is one clamp(X, 0.0, 1.0)."""
    if not expr.startswith('clamp(') or _paren_end(expr, 5) != len(expr):
        return False
    return [a.strip() for a in _top_args(expr[6:-1])[1:]] == ['0.0', '1.0']


def pass_logclamp(text):
    """The translator's guard of a logarithm, clamp(log2(x), -FLT_MAX, FLT_MAX), where x is a value clamped to 0..1 (a specular
    term's pow is log2, a product and exp2): the logarithm is at most 0, so the upper bound never acts and an FMNMX goes. The same
    bits for every x: a NaN is 0 after its own clamp, and max gives the bound for a NaN as the clamp does."""
    span = main_span(text)
    if not span or 'clamp(log2(' not in text:
        return text
    a0, b0 = span
    body = text[a0:b0]
    m = re.search(r'\bfloat (_\d+) = uintBitsToFloat\(g_UboShared\.v\[83u\]\.w\);', body)
    if not m:
        return text

    def once(var):
        """var is written only where it is declared."""
        return len(re.findall(r'(?<![\w.])' + var + r'(?:\.[xyzw]+)?\s*(?:(?:[-+*/%&|^]|<<|>>)?=(?!=)|\+\+|--)', body)) == 1

    hi = m.group(1)
    lo = re.search(r'\bfloat (_\d+) = -' + hi + ';', body)
    los = {f'-{hi}'} | ({lo.group(1)} if lo and once(lo.group(1)) else set())
    if not once(hi):
        return text
    known = {}

    def zero_to_one(expr):
        if re.fullmatch(r'_\d+', expr):
            if expr not in known:
                d = re.search(r'\bfloat ' + expr + r' = ([^;]*);', body)
                known[expr] = bool(d) and _saturated(d.group(1).strip()) and once(expr)
            return known[expr]
        return _saturated(expr)

    out, i = [], 0
    for mm in re.finditer(r'\bclamp\((?=log2\()', body):
        if mm.start() < i:
            continue
        end = _paren_end(body, mm.end() - 1)
        args = [x.strip() for x in _top_args(body[mm.end():end - 1])] if end > 0 else []
        if len(args) != 3 or args[2] != hi or args[1] not in los or _paren_end(args[0], 4) != len(args[0]) or \
                not zero_to_one(args[0][5:-1].strip()):
            continue
        out.append(body[i:mm.start()] + f'max({args[0]}, {args[1]})')
        i = end
    if not out:
        return text
    return text[:a0] + ''.join(out) + body[i:] + text[b0:]


# ---------------------------------------------------------------------------------------------------------------------
# pass: dmc_pwl_fast - dmc_devil-nx (e3cbf45e, its "Wave 2": "Replace Xbox 360 17-op branchy PWL sRGB decode blocks with a
# branchless 4-segment convex fit"). shader_common.h's renutPWLGammaToLinear (a texture fetch's gamma sign: three compares,
# two nested selects for the scale and the offset, a trunc) as the largest of four lines. NOT exact: at most 0.0019 from
# the console's decode over 0..1 (0.49 of an 8-bit step; checked here at 4,081 points, at the 256 texel values 0.0019,
# 1.9 of the decode's 1023 steps), and continuous where the console's steps. Off unless DMC_GLSL_PWL_FAST=1 when the
# package is made: every shader's text as before (no DKSH re-key). A gamma fetch through asura_renut_hw_srgb's sRGB views
# has no such block.

_PWL_BLOCK_RE = re.compile(
    r'float (_\d+) = clamp\((_\d+(?:\.[xyzw])?), 0\.0, 1\.0\);\s*'
    r'bool (_\d+) = \1 >= 0\.3764705955982208251953125;\s*'
    r'bool (_\d+) = \1 >= 0\.752941191196441650390625;\s*'
    r'bool (_\d+) = \1 >= 0\.2509804069995880126953125;\s*'
    r'float (_\d+) = dk_sel\(\3, \(dk_sel\(\4, 0\.0078125, 0\.00390625\)\), \(dk_sel\(\5, 0\.001953125, 0\.0009765625\)\)\);\s*'
    r'float (_\d+) = \(\(\1 \* 261120\.0\) \* \6\) \+ \(dk_sel\(\3, \(dk_sel\(\4, \(-1024\.0\), \(-256\.0\)\)\), \(dk_sel\(\5, \(-64\.0\), 0\.0\)\)\)\);'
)
_PWL_FN = (
    'float dk_pwl_srgb(float v)\n'
    '{\n'
    '    float x = clamp(v, 0.0, 1.0);\n'
    '    return max(max(x * 0.24926686, fma(x, 0.49853372, -0.06256109)),\n'
    '               max(fma(x, 1.00030547, -0.25146628), fma(x, 2.01384040, -1.01384040)));\n'
    '}\n\n'
)


def pass_dmc_pwl_fast(text):
    """Replace Xbox 360 17-op branchy PWL sRGB decode blocks with a branchless 4-segment convex fit."""
    if os.environ.get('DMC_GLSL_PWL_FAST') != '1':  # renut-ultimate: off unless asked for (not exact)
        return text
    if '261120.0' not in text or 'dk_pwl_srgb' in text:
        return text
    original = text
    replaced = 0
    for m in list(_PWL_BLOCK_RE.finditer(text)):
        v_in, v_s, v_t = m.group(2), m.group(6), m.group(7)
        use_pat = f'(({v_t} + trunc({v_t} * {v_s})) * 0.000977517105638980865478515625)'
        if use_pat not in text:
            continue
        # Only rewrite when v_s is strictly internal to the matched PWL block and its single trunc use.
        if len(re.findall(r'\b' + re.escape(v_s) + r'\b', text)) != 3:
            continue
        text = text.replace(m.group(0), f'float {v_t} = dk_pwl_srgb({v_in});', 1)
        text = text.replace(use_pat, v_t, 1)
        replaced += 1
    if replaced:
        with_fn = insert_before_main(text, _PWL_FN)
        return with_fn if with_fn != text else original
    return text


# ---------------------------------------------------------------------------------------------------------------------
# pass: pwl_exact - watchdogs-nx 3c02292f (its Wave 11, "0-ULP PWL"): the same PWL gamma blocks as dmc_pwl_fast, as the
# equal expressions the shader's own arithmetic allows, so the answer is bit for bit the console's (what this pass keeps
# and dmc_pwl_fast does not).
#   decode: the block's x * 261120 * scale + offset is fl(x * 255) * m + off with m = 1, 2, 4, 8 and off = 0, -64, -256, -1024
#   (261120 = 255 * 1024 and the scales are m / 1024: powers of two, exact), and the four lines meet at the thresholds
#   (x255 = 64, 96, 192), so their largest is the segment's value: max(x255, fma(x255, 2, -64), fma(x255, 4, -256),
#   fma(x255, 8, -1024)); trunc(t * s) is 0 below 256, 1 up to 512 and t / 128 above.
#   encode: mix(mix(mix(t, (t + 64) / 2, t >= 64), (t + 256) / 4, t >= 128), (t + 1024) / 8, t >= 512) is the smallest of
#   t, (t + 64) / 2, (t + 256) / 4, (t + 1024) / 8 (concave), each the one fma(t, 1/2^k, 32 * 2^k...) rounds once.
# Checked over EVERY float of [0, 1] (tools/tests/pwl_exact_check.py --full: 0 of 1,065,353,217 differ, decode and encode).
# On unless RENUT_GLSL_PWL_EXACT=0 when the package is made (every PWL shader's text changes: its DKSH keys with it).
PWL_EXACT = os.environ.get('RENUT_GLSL_PWL_EXACT', '1') != '0'
_PWL_DEC_EXACT_FN = (
    'float dk_pwl_dec_exact(float v)\n'
    '{\n'
    '    float x = clamp(v, 0.0, 1.0);\n'
    '    float x255 = x * 255.0;\n'
    '    float t = max(max(x255, fma(x255, 2.0, -64.0)), max(fma(x255, 4.0, -256.0), fma(x255, 8.0, -1024.0)));\n'
    '    float tr = dk_sel(t >= 512.0, trunc(t * 0.0078125), dk_sel(t >= 256.0, 1.0, 0.0));\n'
    '    return (t + tr) * 0.000977517105638980865478515625;\n'
    '}\n\n'
)
_PWL_ENC_EXACT_FN = (
    'vec3 dk_pwl_enc_exact(vec3 v)\n'
    '{\n'
    '    vec3 t = clamp(v, vec3(0.0), vec3(1.0)) * 1024.0;\n'
    '    vec3 r = min(min(t, fma(t, vec3(0.5), vec3(32.0))), min(fma(t, vec3(0.25), vec3(64.0)), '
    'fma(t, vec3(0.125), vec3(128.0))));\n'
    '    return r * vec3(0.0039215688593685626983642578125);\n'
    '}\n\n'
)
_PWL_ENC_RE = re.compile(
    r'vec3 (_\d+) = clamp\(([^;]+), vec3\(0\.0\), vec3\(1\.0\)\) \* 1024\.0;\s*'
    r'vec3 (_\d+) = mix\(mix\(mix\(\1, \(\1 \+ vec3\(64\.0\)\) \* vec3\(0\.5\), greaterThanEqual\(\1, vec3\(64\.0\)\)\), '
    r'\(\1 \+ vec3\(256\.0\)\) \* vec3\(0\.25\), greaterThanEqual\(\1, vec3\(128\.0\)\)\), '
    r'\(\1 \+ vec3\(1024\.0\)\) \* vec3\(0\.125\), greaterThanEqual\(\1, vec3\(512\.0\)\)\) \* '
    r'vec3\(0\.0039215688593685626983642578125\);'
)


def _only_in(text, name, times):
    """True when the temporary `name` occurs exactly `times` times in the whole shader (all inside the block replaced)."""
    return len(re.findall(r'\b' + re.escape(name) + r'\b', text)) == times


def pass_pwl_exact(text):
    """Bit-exact branchless PWL gamma decode (the texture-fetch block of renutPWLGammaToLinear) and encode, in place of the
    blocks' nested selects. A block is replaced only when every temporary it defines is used inside it and nowhere else
    (a clamp or compare another statement reads would be left undefined). RENUT_GLSL_PWL_EXACT=0: the shader as it was."""
    if not PWL_EXACT:
        return text
    dec_done = enc_done = False
    original = text
    if '261120.0' in text and 'dk_pwl_dec_exact' not in text and 'dk_pwl_srgb' not in text:
        for m in list(_PWL_BLOCK_RE.finditer(text)):
            v_clamp, v_in, v_b3, v_b4, v_b5, v_s, v_t = m.group(1), m.group(2), m.group(3), m.group(4), m.group(5), m.group(6), m.group(7)
            use_pat = f'(({v_t} + trunc({v_t} * {v_s})) * 0.000977517105638980865478515625)'
            if use_pat not in text:
                continue
            # the clamp: decl + three compares + the offset line's product = 5; each bool: decl + scale + offset = 3
            if not (_only_in(text, v_clamp, 5) and _only_in(text, v_b3, 3) and _only_in(text, v_b4, 3) and
                    _only_in(text, v_b5, 3) and _only_in(text, v_s, 3) and _only_in(text, v_t, 3)):
                continue
            text = text.replace(m.group(0), f'float {v_t} = dk_pwl_dec_exact({v_in});', 1)
            text = text.replace(use_pat, v_t, 1)
            dec_done = True
    if ('greaterThanEqual(' in text and '0.0039215688593685626983642578125' in text and 'dk_pwl_enc_exact' not in text):
        snapshot = text

        def _enc_sub(m):
            nonlocal enc_done
            v_tmp, v_in, v_out = m.group(1), m.group(2), m.group(3)
            if not _only_in(snapshot, v_tmp, 8):
                return m.group(0)
            enc_done = True
            return f'vec3 {v_out} = dk_pwl_enc_exact({v_in});'

        text = _PWL_ENC_RE.sub(_enc_sub, text)
    if not dec_done and not enc_done:
        return original
    helpers = (_PWL_DEC_EXACT_FN if dec_done else '') + (_PWL_ENC_EXACT_FN if enc_done else '')
    with_fn = insert_before_main(text, helpers)
    return with_fn if with_fn != text else original


# ssasr-nx (2026-12-01, the Sunshine Tour shader work): passes layers (A/B 330), fltneg (331), scaledsize (332) and rcptab (333). Each reads a
# constant render/draw.cpp SasrtSpecWordsOf sets only where it is exact; 0 (the default) keeps the shader as it was.

def _texb_words(text):
    """The banjo-dk line's texb=: binding -> the byte offset of its texture word in the shared constants."""
    m = re.search(r'^// banjo-dk [^\n]*\btexb=(\S+)', text, re.M)
    out = {}
    if m:
        for item in m.group(1).split(','):
            parts = item.split(':')
            if len(parts) >= 2 and parts[0].isdigit() and parts[1].isdigit():
                out[int(parts[0])] = int(parts[1])
    return out


def _header_add(text, field):
    return re.sub(r'^// banjo-dk [^\n]*', lambda m: m.group(0) + ' ' + field, text, count=1, flags=re.M)


# The five passes' check on the console (constant 1407, render/draw.cpp ssasr_gpu_sun_verify, off): where an item is on,
# both its value and the shader's own are made, the shader's used, and the pixel painted magenta when any bit of the two
# differs (as pass txq's verify does for the texture sizes). Pixel shaders only.
SUNV_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1407\n#define SPIRV_CROSS_CONSTANT_ID_1407 0u\n#endif\n'
             'const bool g_ssasrSunVerify = SPIRV_CROSS_CONSTANT_ID_1407 != 0u;\n')
SUNV_FUNCS = ('bool g_dkSunBad = false;\n'
              'float dk_sun_check(float n, float o) { g_dkSunBad = g_dkSunBad || floatBitsToUint(n) != floatBitsToUint(o); return o; }\n'
              'vec2 dk_sun_check(vec2 n, vec2 o) { g_dkSunBad = g_dkSunBad || any(notEqual(floatBitsToUint(n), floatBitsToUint(o))); return o; }\n'
              'vec3 dk_sun_check(vec3 n, vec3 o) { g_dkSunBad = g_dkSunBad || any(notEqual(floatBitsToUint(n), floatBitsToUint(o))); return o; }\n'
              'uint dk_sun_check(uint n, uint o) { g_dkSunBad = g_dkSunBad || n != o; return o; }\n'
              'int dk_sun_check(int n, int o) { g_dkSunBad = g_dkSunBad || n != o; return o; }\n'
              'bool dk_sun_check(bool n, bool o) { g_dkSunBad = g_dkSunBad || n != o; return o; }\n')


def _sun_sel(cond, new, old, verify=True):
    """`cond ? new : old`, with the check (constant 1407) where verify."""
    if not verify:
        return f'(({cond}) ? ({new}) : ({old}))'
    return f'(({cond}) ? (g_ssasrSunVerify ? dk_sun_check({new}, {old}) : ({new})) : ({old}))'


def _sun_verify_finish(text):
    """The check's constant, functions and paint (once)."""
    if 'g_dkSunBad' in text or 'g_ssasrSunVerify' not in text or 'out_var_SV_Target0' not in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b].rstrip() + ('\n    if (g_ssasrSunVerify && g_dkSunBad)\n    {\n'
                                 '        out_var_SV_Target0 = vec4(1.0, 0.0, 1.0, 1.0);\n    }\n')
    text = text[:a] + body + text[b:]
    text = insert_before_main(text, SUNV_FUNCS)
    return insert_globals(text, SUNV_DECL)


LAYERS_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1400\n#define SPIRV_CROSS_CONSTANT_ID_1400 0u\n#endif\n'
               'const uint g_ssasrLayers = SPIRV_CROSS_CONSTANT_ID_1400;\n')
_LAYERS_SIZE = re.compile(r'\buvec3 (_\d+) = uvec3\(\(\(g_banjoTxq == 1u\) \? ivec3\(g_UboTexSize\.v\[(\d+)u\]\.xyz\)')


def pass_layers(text):
    """A stacked texture's layer count (the 2D array's layers: its size query's z, pass txq's buffer) is converted to
    float at every pixel and its layer arithmetic done there: the coordinate times the count, floors, the wrap's
    division, the clamp to count - 1. Constant 1400 (render/draw.cpp, ssasr_gpu_stack_layers_spec): 3 bits for each of
    fetch constants 8-15, k != 0 when the draw's stacked texture there has 2^(k-1) layers (a power of two up to 64, so
    every product and quotient of it is exact: the GPU's FMUL and MUFU.RCP of a power of two give what the compiler's
    folding gives). `float(SIZE.z)` of a sampler2DArray binding whose texture word is fetch constant r's 3D word (r 8-15)
    takes it then. Default 0: the size read as before. Pixel shaders only."""
    if 'g_ssasrLayers' in text or 'g_UboTexSize' not in text:
        return text
    words = _texb_words(text)
    types = {int(m.group(2)): m.group(1) for m in re.finditer(r'uniform (\w+) dk_tex_b(\d+);', text)}
    done = 0
    for m in _LAYERS_SIZE.finditer(text):
        var, b = m.group(1), int(m.group(2))
        if types.get(b) != 'sampler2DArray':
            continue
        word = words.get(b)
        if word is None or not 128 <= word < 256 or word % 4:
            continue
        r = (word - 128) // 4
        if not 8 <= r < 16:
            continue
        sh = 3 * (r - 8)
        k = f'((g_ssasrLayers >> {sh}u) & 7u)'
        new = text.replace(f'float({var}.z)', _sun_sel(f'{k} != 0u', f'float(1u << ({k} - 1u))', f'float({var}.z)'))
        if new != text:
            text = new
            done += 1
    # the same size read inline: float(uvec3(SIZE).z)
    out, i = [], 0
    for m in re.finditer(r'float\(uvec3\(\(\(g_banjoTxq == 1u\) \? ivec3\(g_UboTexSize\.v\[(\d+)u\]\.xyz\)', text):
        if m.start() < i:
            continue
        b = int(m.group(1))
        u_end = _paren_end(text, m.start() + len('float(uvec3'))
        word = words.get(b)
        if u_end < 0 or not text.startswith('.z)', u_end) or types.get(b) != 'sampler2DArray' or word is None or                 not 128 <= word < 256 or word % 4 or not 8 <= (word - 128) // 4 < 16:
            continue
        sh = 3 * ((word - 128) // 4 - 8)
        k = f'((g_ssasrLayers >> {sh}u) & 7u)'
        out.append(text[i:m.start()] + _sun_sel(f'{k} != 0u', f'float(1u << ({k} - 1u))', text[m.start():u_end + 3]))
        i = u_end + 3
        done += 1
    out.append(text[i:])
    text = ''.join(out)
    if not done:
        return text
    return _sun_verify_finish(insert_globals(text, LAYERS_DECL))


FLTNEG_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1403\n#define SPIRV_CROSS_CONSTANT_ID_1403 0u\n#endif\n'
               'const bool g_ssasrFltNeg = SPIRV_CROSS_CONSTANT_ID_1403 != 0u;\n')


def pass_fltneg(text):
    """Renut's Xenos clamps (rcp, rsq, log...: clamp(x, -FLT_MAX, FLT_MAX)) read FLT_MAX from the shared constants
    (v[83].w) and negate it in the shader: an instruction, and a register held from there to the shader's last clamp.
    Constant 1403 = 1 (render/draw.cpp, ssasr_gpu_flt_max_neg): every draw's shared constants hold -FLT_MAX at
    v[94].w (SharedConstants::pad_1512[1]), so each negation reads it instead: the same bits. Both stages."""
    if 'g_ssasrFltNeg' in text:
        return text
    m = re.search(r'\bfloat (_\d+) = uintBitsToFloat\(g_UboShared\.v\[83u\]\.w\);', text)
    if not m or not re.search(r'\bv\[97\];\s*\}\s*g_UboShared;', text):
        return text
    var = m.group(1)
    frag = not re.search(r'\bgl_Position\b', text)
    repl = _sun_sel('g_ssasrFltNeg', 'uintBitsToFloat(g_UboShared.v[94u].w)', f'-{var}', frag)
    new = re.sub(r'(?<=[(,=?:] )-' + var + r'\b(?!\.)|(?<=\()-' + var + r'\b(?!\.)', lambda _m: repl, text)
    if new == text:
        return text
    new = insert_globals(new, FLTNEG_DECL)
    return _sun_verify_finish(new) if frag else new


STEP_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1401\n#define SPIRV_CROSS_CONSTANT_ID_1401 0u\n#endif\n'
             'const uint g_ssasrStepKnown0 = SPIRV_CROSS_CONSTANT_ID_1401;\n'
             '#ifndef SPIRV_CROSS_CONSTANT_ID_1402\n#define SPIRV_CROSS_CONSTANT_ID_1402 0u\n#endif\n'
             'const uint g_ssasrStepKnown1 = SPIRV_CROSS_CONSTANT_ID_1402;\n')
STEPSIZE_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1404\n#define SPIRV_CROSS_CONSTANT_ID_1404 0u\n#endif\n'
                 'const bool g_ssasrStepSize = SPIRV_CROSS_CONSTANT_ID_1404 != 0u;\n')
STEPRCP_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1405\n#define SPIRV_CROSS_CONSTANT_ID_1405 0u\n#endif\n'
                'const bool g_ssasrStepRcp = SPIRV_CROSS_CONSTANT_ID_1405 != 0u;\n')
_STEP_CODE = re.compile(r'\buint (_\d+) = g_sasrtOneX \? 0u : (.*);$', re.M)
_STEP_WORD = re.compile(r'g_UboShared\.v\[(\d+)u\]\.([xyzw]) >> 26u')
_STEP_SIZEVAR = re.compile(r'\buvec([23]) (_\d+) = uvec[23]\(\(\(g_banjoTxq == 1u\) \? ivec[23]\(g_UboTexSize\.v\[(\d+)u\]')


def _step_context(text):
    """(binding of each size variable, the texture word byte of each scale code variable, texb words)."""
    sizevars = {m.group(2): int(m.group(3)) for m in _STEP_SIZEVAR.finditer(text)}
    codes = {}
    for m in _STEP_CODE.finditer(text):
        w = _STEP_WORD.findall(m.group(2))
        if len(set(w)) == 1:
            v, c = w[0]
            codes[m.group(1)] = int(v) * 16 + 'xyzw'.index(c) * 4
    return sizevars, codes, _texb_words(text)


def _size_binding(x, sizevars):
    """The binding whose size the text x is (`_N.xy` of a size variable, `uvec2(...g_UboTexSize.v[b]...)` of one
    binding), or None."""
    x = _strip_parens(x)
    m = re.fullmatch(r'(_\d+)\.xy', x)
    if m:
        return sizevars.get(m.group(1))
    bs = set(int(b) for b in re.findall(r'g_UboTexSize\.v\[(\d+)u\]', x))
    if x.startswith('uvec2(') and _paren_end(x, 5) == len(x) and len(bs) == 1 and \
            not re.search(r'\b_\d+\b', x) and 'gl_' not in x:
        return bs.pop()
    return None


def _roundtrip_at(text, j, sizevars, codes, words):
    """text[j:] starts `vec2(uvec2(roundEven(vec2(X) / vec2(CHAIN))))`: (end, binding, d, r) when X is one binding's size,
    CHAIN's scale code is that binding's texture word's (a 2D or 3D word of fetch constant r < 16), else None."""
    if not text.startswith('vec2(uvec2(roundEven(vec2(', j):
        return None
    end = _paren_end(text, j + 4)
    u_end = _paren_end(text, j + 10)  # uvec2(...)
    r_end = _paren_end(text, j + 20)  # roundEven(...)
    if end < 0 or u_end < 0 or r_end != u_end - 1 or end not in (u_end + 1, u_end + 4) or             (end == u_end + 4 and not text.startswith('.xy)', u_end)):
        return None  # vec2(uvec2(roundEven(...))) or vec2(uvec2(roundEven(...)).xy)
    inner = text[j + len('vec2(uvec2(roundEven('):r_end - 1]  # vec2(X) / vec2(CHAIN)
    x_end = _paren_end(inner, 4)
    if x_end < 0 or not inner.startswith(' / vec2(', x_end) or _paren_end(inner, x_end + 7) != len(inner):
        return None
    b = _size_binding(inner[5:x_end - 1], sizevars)
    if b is None:
        return None
    chain = inner[x_end + 8:-1]
    mv = re.search(r'\((_\d+) == \d+u\)', chain)
    if not mv or mv.group(1) not in codes:
        return None
    word = codes[mv.group(1)]
    if words.get(b) != word or word >= 256 or word % 4:
        return None
    d, r = word // 128, (word % 128) // 4
    if r >= 16:
        return None
    return end, b, d, r


def pass_scaledsize(text):
    """A fetch's texel step divides by the texture's size at the draw's scale, `vec2(uvec2(roundEven(vec2(SIZE) /
    FACTOR)))`: the size converted, a seven-way select of the factor on the texture word's scale code (two of them a
    constant buffer height over 720), its reciprocal, the products rounded to integers and converted back: a dozen
    instructions a fetch constant, a third of them at quarter rate. render/draw.cpp (ssasr_gpu_texel_step_size) proves
    the result for the draw where every reciprocal the GPU could use gives it (plume::Deko3DTexelStepSize): constant
    1401 (2D words) / 1402 (3D words) bit r for fetch constant r, and 1404 = 1; plume then pushes it as floats into the
    texture size buffer's entry 64 + k for binding k (the banjo-dk line's tsx=). The round trip of binding k whose scale
    code is its own texture word's takes the entry then. Default 0: as before. Pixel shaders only."""
    if 'g_ssasrStepSize' in text or 'roundEven(vec2(' not in text or 'g_UboTexSize' not in text:
        return text
    sizevars, codes, words = _step_context(text)
    out, i, mask = [], 0, 0
    while True:
        j = text.find('vec2(uvec2(roundEven(vec2(', i)
        if j < 0:
            out.append(text[i:])
            break
        rt = _roundtrip_at(text, j, sizevars, codes, words)
        if not rt:
            out.append(text[i:j + 1])
            i = j + 1
            continue
        end, b, d, r = rt
        cond = f'(g_ssasrStepSize && ((g_ssasrStepKnown{d} >> {r}u) & 1u) != 0u)'
        out.append(text[i:j] + _sun_sel(cond, f'uintBitsToFloat(g_UboTexSize.v[{64 + b}u].xy)', text[j:end]))
        mask |= 1 << b
        i = end
    if not mask:
        return text
    text = ''.join(out)
    return _step_finish(text, STEPSIZE_DECL, mask)


def _step_finish(text, decl, mask):
    text = text.replace('uvec4 v[64];\n} g_UboTexSize;', 'uvec4 v[96];\n} g_UboTexSize;')
    m = re.search(r'^// banjo-dk [^\n]*\btsx=0x([0-9a-fA-F]+)', text, re.M)
    if m:
        text = text.replace(m.group(0), m.group(0)[:-len(m.group(1))] + '%x' % (int(m.group(1), 16) | mask), 1)
    else:
        text = _header_add(text, 'tsx=0x%x' % mask)
    if 'const uint g_ssasrStepKnown0' not in text:
        decl = STEP_DECL + decl
    return _sun_verify_finish(insert_globals(text, decl))


def _step_leaves(expr, sizevars, codes, words):
    """The (binding, d, r) of a texel step's divisor: a ternary (any depth) whose every leaf is the binding's float size
    (`vec2(X)` of its size) or its round trip (pass scaledsize's or not), all one binding; None otherwise. d / r: the
    round trip's word (a divisor with none: the binding's own word)."""
    e = _strip_parens(expr)
    # a top-level ternary: COND ? A : B
    depth, q = 0, -1
    for k, c in enumerate(e):
        depth += (c == '(') - (c == ')')
        if c == '?' and depth == 0:
            q = k
            break
    if q >= 0:
        depth, colon = 0, -1
        for k in range(q + 1, len(e)):
            c = e[k]
            depth += (c == '(') - (c == ')')
            if depth == 0 and c == '?':
                return None  # nested without parentheses: not one of the translator's
            if depth == 0 and c == ':':
                colon = k
                break
        if colon < 0:
            return None
        a = _step_leaves(e[q + 1:colon], sizevars, codes, words)
        b = _step_leaves(e[colon + 1:], sizevars, codes, words)
        if not a or not b:
            return None
        if a[0] != b[0]:
            return None
        # the word from the round trip when one has it
        return a if a[1] is not None else b
    if e.startswith('vec2(uvec2(roundEven(vec2(') and _paren_end(e, 4) == len(e) and             _roundtrip_at(e, 0, sizevars, codes, words):
        rt = _roundtrip_at(e, 0, sizevars, codes, words)
        return (rt[1], rt[2], rt[3]) if rt else None
    if e.startswith('dk_sun_check(') and _paren_end(e, 12) == len(e):
        args = _top_args(e[13:-1])
        if len(args) == 2:
            a = _step_leaves(args[0], sizevars, codes, words)
            b = _step_leaves(args[1], sizevars, codes, words)
            if a and b and a[0] == b[0]:
                return a if a[1] is not None else b
        return None
    if e.startswith('uintBitsToFloat(g_UboTexSize.v[') and e.endswith('].xy)'):
        m = re.fullmatch(r'uintBitsToFloat\(g_UboTexSize\.v\[(\d+)u\]\.xy\)', e)
        return (int(m.group(1)) - 64, None, None) if m and int(m.group(1)) >= 64 else None
    if e.startswith('vec2(') and _paren_end(e, 4) == len(e):
        b = _size_binding(e[5:-1], sizevars)
        return (b, None, None) if b is not None else None
    return None


def pass_rcptab(text):
    """A fetch's texel step is K / SIZE (K the fetch's offset in texels, SIZE the texture's size at the draw's scale):
    MUFU.RCP of each component (quarter rate) and a product. render/draw.cpp (ssasr_gpu_texel_step_rcp) has the GPU's
    own reciprocals of 1-16384 (backend/video.cpp: a compute shader's 1.0 / n at start) and proves SIZE for the draw
    (constants 1401 / 1402 as pass scaledsize reads them, 1405 = 1); plume pushes the reciprocals of SIZE into entry
    64 + k (.zw). `vec2(K) / D`, D a divisor of one binding k's sizes (its float size, its round trip), is then
    `vec2(K) * entry.zw`: the product the GPU made of the same reciprocal, the same expression shape (a product feeding
    the coordinate's sum). Default 0: as before. Pixel shaders only."""
    if 'g_ssasrStepRcp' in text or 'g_UboTexSize' not in text:
        return text
    sizevars, codes, words = _step_context(text)
    # Port 2007 (scconv-nx, 2026-12-26): any other numerator too (a position in texels, a taps' offset from the constants).
    # uam makes X / D of X * rcp(D), so X * entry is the same product; and X * (vec2(1.0) / D) is X / D again where the
    # draw's size is not certain (1.0 * rcp(D) folds), which leaves X, however long, where it stands.
    pat = re.compile(r'(?:(?<![\w.])vec2\((-?[0-9.]+(?:, -?[0-9.]+)?)\))? / (?=\(|vec2\(uvec2\(roundEven\()')
    out, i, mask = [], 0, 0
    for m in pat.finditer(text):
        if m.start() < i:
            continue
        open_at = m.end()
        end = _paren_end(text, open_at if text[open_at] == '(' else open_at + 4)
        if end < 0:
            continue
        leaf = _step_leaves(text[open_at:end], sizevars, codes, words)
        if not leaf:
            continue
        b, d, r = leaf
        if d is None:
            word = words.get(b)
            if word is None or word >= 256 or word % 4:
                continue
            d, r = word // 128, (word % 128) // 4
            if r >= 16:
                continue
        k = f'vec2({m.group(1)})' if m.group(1) else None
        cond = f'(g_ssasrStepRcp && ((g_ssasrStepKnown{d} >> {r}u) & 1u) != 0u)'
        entry = f'uintBitsToFloat(g_UboTexSize.v[{64 + b}u].zw)'
        out.append(text[i:m.start()] + (
            _sun_sel(cond, f'{k} * {entry}', f'{k} / {text[open_at:end]}') if k else
            ' * ' + _sun_sel(cond, entry, f'(vec2(1.0) / {text[open_at:end]})')))
        mask |= 1 << b
        i = end
    if not mask:
        return text
    out.append(text[i:])
    return _step_finish(''.join(out), STEPRCP_DECL, mask)


# ---------------------------------------------------------------------------------------------------------------------
# pass: preshader — a pixel shader's uniform-only arithmetic made once a draw on the CPU (ssasr-nx, 2026-12-01, the
# Sunshine Tour shader work; A/B 334, constant 1406)

PRE_BASE = 257   # the pixel constant buffer's registers 257-264 (render/draw.cpp kPreshaderRegisters)
PRE_SLOTS = 32
PRE_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1406\n#define SPIRV_CROSS_CONSTANT_ID_1406 0u\n#endif\n'
            'const bool g_ssasrPre = SPIRV_CROSS_CONSTANT_ID_1406 != 0u;\n')
# ssasr-nx (2026-12-01, the second set): the parts that also take reciprocals and min / max / clamp against a constant
# other than zero, in registers 265-271 (28 slots), read with constant 1408 (ssasr_gpu_preshader_rcp).
PRX_BASE = 265
PRX_SLOTS = 28
PRX_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1408\n#define SPIRV_CROSS_CONSTANT_ID_1408 0u\n#endif\n'
            'const bool g_ssasrPre2 = SPIRV_CROSS_CONSTANT_ID_1408 != 0u;\n')
_PRE_TOKEN = re.compile(r'\s*(?:(\d+\.\d*(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+|\d+u?)|([A-Za-z_]\w*)|'
                        r'(&&|\|\||\^\^|==|!=|<=|>=|<<|>>|[-+*/%<>!~&|^?:()\[\],.]))')
_PRE_BIN = {'||': 1, '^^': 2, '&&': 3, '|': 4, '^': 5, '&': 6, '==': 7, '!=': 7, '<': 8, '>': 8, '<=': 8, '>=': 8,
            '<<': 9, '>>': 9, '+': 10, '-': 10, '*': 11, '/': 11, '%': 11}


class _PreNode:
    __slots__ = ('k', 'v', 'a', 's', 'e', 't')

    def __init__(self, k, v, a, s, e):
        self.k, self.v, self.a, self.s, self.e, self.t = k, v, a, s, e, None


def _pre_tokens(text):
    out, i = [], 0
    while i < len(text):
        m = _PRE_TOKEN.match(text, i)
        if not m or m.end() == i:
            if text[i:].strip() == '':
                break
            return None
        start = m.start(m.lastindex)
        kind = ('num', 'id', 'op')[m.lastindex - 1]
        out.append((kind, m.group(m.lastindex), start, m.end()))
        i = m.end()
    return out


class _PreParser:
    def __init__(self, toks):
        self.t, self.i = toks, 0

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else (None, None, -1, -1)

    def take(self, val=None):
        tok = self.peek()
        if tok[0] is None or (val is not None and tok[1] != val):
            raise ValueError('parse')
        self.i += 1
        return tok

    def expr(self):
        c = self.binary(1)
        if self.peek()[1] == '?':
            self.take('?')
            a = self.expr()
            self.take(':')
            b = self.expr()
            return _PreNode('tern', None, [c, a, b], c.s, b.e)
        return c

    def binary(self, prec):
        lhs = self.unary()
        while True:
            tok = self.peek()
            p = _PRE_BIN.get(tok[1]) if tok[0] == 'op' else None
            if p is None or p < prec:
                return lhs
            self.take()
            rhs = self.binary(p + 1)
            lhs = _PreNode('bin', tok[1], [lhs, rhs], lhs.s, rhs.e)

    def unary(self):
        tok = self.peek()
        if tok[0] == 'op' and tok[1] in ('-', '!', '~', '+'):
            self.take()
            x = self.unary()
            return _PreNode('un', tok[1], [x], tok[2], x.e)
        return self.postfix(self.primary())

    def primary(self):
        tok = self.take()
        if tok[0] == 'num':
            return _PreNode('num', tok[1], [], tok[2], tok[3])
        if tok[0] == 'id':
            if self.peek()[1] == '(':
                self.take('(')
                args = []
                if self.peek()[1] != ')':
                    args.append(self.expr())
                    while self.peek()[1] == ',':
                        self.take(',')
                        args.append(self.expr())
                end = self.take(')')
                return _PreNode('call', tok[1], args, tok[2], end[3])
            return _PreNode('id', tok[1], [], tok[2], tok[3])
        if tok[1] == '(':
            x = self.expr()
            end = self.take(')')
            return _PreNode('paren', None, [x], tok[2], end[3])
        raise ValueError('parse')

    def postfix(self, x):
        while True:
            tok = self.peek()
            if tok[1] == '.':
                self.take('.')
                name = self.take()
                x = _PreNode('mem', name[1], [x], x.s, name[3])
            elif tok[1] == '[':
                self.take('[')
                idx = self.expr()
                end = self.take(']')
                x = _PreNode('idx', None, [x, idx], x.s, end[3])
            else:
                return x


def _pre_parse(text):
    toks = _pre_tokens(text)
    if not toks:
        return None
    p = _PreParser(toks)
    try:
        n = p.expr()
    except (ValueError, IndexError, RecursionError):
        return None
    return n if p.i == len(toks) else None


_PRE_COMP = {'x': 0, 'y': 1, 'z': 2, 'w': 3}
_PRE_FCMP = {'<': 'flt', '<=': 'fle', '>': 'fgt', '>=': 'fge', '==': 'feq', '!=': 'fne'}
_PRE_UCMP = {'<': 'ult', '<=': 'ule', '>': 'ugt', '>=': 'uge', '==': 'ieq', '!=': 'ine'}
_PRE_SCMP = {'<': 'slt', '<=': 'sle', '>': 'sgt', '>=': 'sge', '==': 'ieq', '!=': 'ine'}
_PRE_COSTLY = {'fadd', 'fsub', 'fmul', 'flt', 'fle', 'fgt', 'fge', 'feq', 'fne', 'f2u', 'f2i', 'u2f', 'i2f', 'b2f',
               'floor', 'ceil', 'trunc', 'sel', 'frcp', 'fmin', 'fmax'}
_PRE_EXT = {'frcp', 'fmin', 'fmax'}


def _pre_nonzero_const(toks):
    """A constant other than zero and NaN: a float literal, or the clamps' FLT_MAX (v[83].w) or its negation."""
    if toks in (['S83.3'], ['S83.3', 'fneg']):
        return True
    if len(toks) == 1 and toks[0].startswith('K'):
        b = int(toks[0][1:], 16)
        return (b & 0x7FFFFFFF) != 0 and (b & 0x7F800000) != 0 and (b & 0x7F800000) != 0x7F800000
    return False


def _pre_uniform_index(n):
    """g_UboPixel.v[Nu].c -> ('P', N, c); g_UboShared.v[Nu].c -> ('S', N, c); else None."""
    if n.k != 'mem' or n.v not in _PRE_COMP:
        return None
    ix = n.a[0]
    if ix.k != 'idx' or ix.a[0].k != 'mem' or ix.a[0].v != 'v' or ix.a[0].a[0].k != 'id':
        return None
    blk = ix.a[0].a[0].v
    i = ix.a[1]
    if i.k != 'num' or not re.fullmatch(r'\d+u?', i.v):
        return None
    reg = int(i.v.rstrip('u'))
    if blk == 'g_UboPixel' and reg < 256:
        return ('P', reg, _PRE_COMP[n.v])
    if blk == 'g_UboShared' and reg < 97:
        return ('S', reg, _PRE_COMP[n.v])
    return None


def _pre_float_bits(text):
    import struct
    v = float(text)
    b = struct.unpack('<I', struct.pack('<f', v))[0]
    if struct.unpack('<f', struct.pack('<I', b))[0] != v:
        return None  # not exactly a single (the compiler would round it: leave it to the compiler)
    return b


class _PreCtx:
    def __init__(self, types, defs):
        self.types, self.defs, self.memo = types, defs, {}
        self.ext = False  # the second set's operations (reciprocals, min / max / clamp against a constant)

    def prog(self, n, parent=None):
        """(type, tokens) of n when it is uniform and every op is exact on the CPU, else None. 'parent': the operator
        above (a product under + or - may be fused by the GPU: not taken)."""
        k = n.k
        if k == 'paren':
            return self.prog(n.a[0], parent)
        if k == 'num':
            v = n.v
            if v.endswith('u'):
                return ('uint', [f'K{int(v[:-1]) & 0xFFFFFFFF:x}'])
            if '.' in v or 'e' in v or 'E' in v:
                b = _pre_float_bits(v)
                return ('float', [f'K{b:x}']) if b is not None else None
            return ('int', [f'K{int(v) & 0xFFFFFFFF:x}'])
        if k == 'id':
            if n.v in ('true', 'false'):
                return ('bool', ['K1' if n.v == 'true' else 'K0'])
            d = self.defs.get(n.v)
            if d is None:
                return None
            key = (n.v, self.ext)
            if key not in self.memo:
                self.memo[key] = None  # cycles
                r = self.prog(d)
                self.memo[key] = r if r and r[0] == self.types.get(n.v) else None
            return self.memo[key]
        if k == 'mem':
            u = _pre_uniform_index(n)
            if not u:
                return None
            return ('float' if u[0] == 'P' else 'uint', [f'{u[0]}{u[1]}.{u[2]}'])
        if k == 'un':
            x = self.prog(n.a[0], n.v if n.v == '-' else None)
            if not x:
                return None
            t, p = x
            if n.v == '-' and t == 'float':
                return ('float', p + ['fneg'])
            if n.v == '-' and t in ('int', 'uint'):
                return (t, ['K0'] + p + ['isub'])
            if n.v == '!' and t == 'bool':
                return ('bool', p + ['bnot'])
            if n.v == '~' and t in ('int', 'uint'):
                return (t, p + ['inot'])
            return None
        if k == 'bin':
            op = n.v
            a = self.prog(n.a[0], op)
            b = self.prog(n.a[1], op)
            if not a or not b:
                return None
            ta, tb = a[0], b[0]
            if ta != tb:
                return None
            t = ta
            if t == 'float':
                if op in ('+', '-'):
                    return ('float', a[1] + b[1] + ['fadd' if op == '+' else 'fsub'])
                if op == '*':
                    if parent in ('+', '-'):
                        return None  # the GPU may fuse it with the sum
                    return ('float', a[1] + b[1] + ['fmul'])
                if op in _PRE_FCMP:
                    return ('bool', a[1] + b[1] + [_PRE_FCMP[op]])
                if op == '/':
                    # the GPU's A / B: A times MUFU.RCP of B (1.0 / B: the reciprocal alone; the second set); B a
                    # literal: the compiler's reciprocal (folded: correctly rounded) instead, a product (both sets)
                    if len(b[1]) == 1 and b[1][0].startswith('K'):
                        import struct
                        bv = struct.unpack('<f', struct.pack('<I', int(b[1][0][1:], 16)))[0]
                        if bv == 0.0 or bv != bv or abs(bv) == float('inf'):
                            return None
                        rb = struct.unpack('<I', struct.pack('<f', 1.0 / bv))[0]
                        if (rb & 0x7F800000) == 0 or a[1] == ['K3f800000']:
                            return None  # a denormal (flushed or not) or a constant: left to the compiler
                        if parent in ('+', '-'):
                            return None
                        return ('float', a[1] + [f'K{rb:x}', 'fmul'])
                    if not self.ext:
                        return None
                    if a[1] == ['K3f800000']:
                        return ('float', b[1] + ['frcp'])
                    if parent in ('+', '-'):
                        return None  # the GPU may fuse the product with the sum
                    return ('float', a[1] + b[1] + ['frcp', 'fmul'])
                return None
            if t in ('uint', 'int'):
                ops = {'+': 'iadd', '-': 'isub', '*': 'imul', '&': 'iand', '|': 'ior', '^': 'ixor'}
                if op in ops:
                    return (t, a[1] + b[1] + [ops[op]])
                if op in ('<<', '>>'):
                    # a literal amount below 32 only (the GPU's shifts by 32 or more are not GLSL's to say)
                    sh = n.a[1].a[0] if n.a[1].k == 'paren' else n.a[1]
                    if sh.k != 'num' or not re.fullmatch(r'\d+u?', sh.v) or int(sh.v.rstrip('u')) >= 32:
                        return None
                    return (t, a[1] + b[1] + ['ishl' if op == '<<' else ('ushr' if t == 'uint' else 'sshr')])
                cmp = _PRE_UCMP if t == 'uint' else _PRE_SCMP
                if op in cmp:
                    return ('bool', a[1] + b[1] + [cmp[op]])
                return None
            if t == 'bool':
                ops = {'&&': 'band', '||': 'bor', '==': 'ieq', '!=': 'ine', '^^': 'ine'}
                if op in ops:
                    return ('bool', a[1] + b[1] + [ops[op]])
            return None
        if k == 'tern':
            c = self.prog(n.a[0])
            a = self.prog(n.a[1], parent)
            b = self.prog(n.a[2], parent)
            if not c or not a or not b or c[0] != 'bool' or a[0] != b[0]:
                return None
            return (a[0], c[1] + a[1] + b[1] + ['sel'])
        if k == 'call':
            f, args = n.v, n.a
            if f == 'dk_sel' and len(args) == 3:
                c = self.prog(args[0])
                a = self.prog(args[1], parent)
                b = self.prog(args[2], parent)
                if not c or not a or not b or c[0] != 'bool' or a[0] != b[0] or a[0] != 'float':
                    return None
                return ('float', c[1] + a[1] + b[1] + ['sel'])
            if self.ext and f in ('min', 'max') and len(args) == 2:
                a = self.prog(args[0], f)
                b = self.prog(args[1], f)
                if not a or not b or a[0] != 'float' or b[0] != 'float' or \
                        not (_pre_nonzero_const(a[1]) or _pre_nonzero_const(b[1])):
                    return None
                return ('float', a[1] + b[1] + ['f' + f])
            if self.ext and f == 'clamp' and len(args) == 3:
                x = self.prog(args[0], f)
                lo = self.prog(args[1], f)
                hi = self.prog(args[2], f)
                if not x or not lo or not hi or {x[0], lo[0], hi[0]} != {'float'} or \
                        not (_pre_nonzero_const(lo[1]) and _pre_nonzero_const(hi[1])):
                    return None
                return ('float', x[1] + lo[1] + ['fmax'] + hi[1] + ['fmin'])
            if len(args) != 1:
                return None
            x = self.prog(args[0], f)
            if not x:
                return None
            t, p = x
            conv = {('float', 'float'): [], ('float', 'uint'): ['u2f'], ('float', 'int'): ['i2f'],
                    ('float', 'bool'): ['b2f'], ('uint', 'uint'): [], ('uint', 'int'): [], ('uint', 'float'): ['f2u'],
                    ('uint', 'bool'): [], ('int', 'int'): [], ('int', 'uint'): [], ('int', 'float'): ['f2i'],
                    ('int', 'bool'): [], ('bool', 'bool'): []}
            if f in ('float', 'uint', 'int', 'bool') and (f, t) in conv:
                if f == 'bool' and t != 'bool':
                    return None
                return (f, p + conv[(f, t)])
            if f == 'uintBitsToFloat' and t == 'uint':
                return ('float', p)
            if f == 'intBitsToFloat' and t == 'int':
                return ('float', p)
            if f == 'floatBitsToUint' and t == 'float':
                return ('uint', p)
            if f == 'floatBitsToInt' and t == 'float':
                return ('int', p)
            if f in ('floor', 'ceil', 'trunc', 'abs') and t == 'float':
                return ('float', p + [{'abs': 'fabs'}.get(f, f)])
            return None
        return None


def _pre_types(text):
    """The scalar temporaries' types and their single definitions (`TYPE _N = EXPR;`) in the text."""
    types, defs = {}, {}
    for m in re.finditer(r'^\s*(float|uint|int|bool) (_\d+) = (.+);$', text, re.M):
        if m.group(2) in types:
            types[m.group(2)] = None  # defined twice: not a single definition
            defs.pop(m.group(2), None)
            continue
        types[m.group(2)] = m.group(1)
        d = _pre_parse(m.group(3))
        if d is not None:
            defs[m.group(2)] = d
    for m in re.finditer(r'^\s*(?:float|uint|int|bool|vec[234]|uvec[234]|ivec[234]|bvec[234]) (_\d+);$', text, re.M):
        types[m.group(1)] = None  # assigned in branches: not a definition
        defs.pop(m.group(1), None)
    for m in re.finditer(r'^\s*(_\d+)(?:\.\w+)? = ', text, re.M):
        types[m.group(1)] = None  # assigned later
        defs.pop(m.group(1), None)
    return types, defs


def pass_preshader(text):
    """Renut's translator leaves the game's own constant arithmetic to every pixel: `1.0 - c7.w`, `c13.z - c13.y`,
    `0.0 < -c55.w`, conversions of the loop and bool words. Each such uniform-only part (pixel float constants, shared
    words, literals; up to 32 a shader) whose operations a CPU makes bit for bit (sums, differences, negations,
    compares, selects, conversions, floors; a product only where nothing adds to it, the GPU fusing a product into a
    sum; no division, min, max or other function: their GPU results are not the CPU's for every input) is made once a
    draw by render/draw.cpp (PushPreshaderLocked: the program on the banjo-dk line's pre=, each float operation with the
    GPU's flush of denormals to zero and its NaN) into the pixel constant buffer's registers 257-264, read there when
    constant 1406 is 1 (ssasr_gpu_preshader). Default 0: as before. Pixel shaders only."""
    if 'g_ssasrPre' in text or 'g_UboPixel' not in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a0, b0 = span
    types, defs = _pre_types(text)
    ctx = _PreCtx(types, defs)
    slots, slots2 = [], []  # (type, tokens): the first set's (1406), the second's (1408)
    keyed, keyed2 = {}, {}
    edits = []  # (start, end, replacement) in text

    def slot_read(t, reg, comp):
        v = f'g_UboPixel.v[{reg}u].{comp}'
        return {'float': v, 'uint': f'floatBitsToUint({v})', 'int': f'floatBitsToInt({v})',
                'bool': f'(floatBitsToUint({v}) != 0u)'}[t]

    def take(r, second):
        sl, ky, lim, base = (slots2, keyed2, PRX_SLOTS, PRX_BASE) if second else (slots, keyed, PRE_SLOTS, PRE_BASE)
        key = (r[0], ' '.join(r[1]))
        if key not in ky:
            if len(sl) >= lim:
                return None
            ky[key] = len(sl)
            sl.append(r)
        k = ky[key]
        return slot_read(r[0], base + k // 4, 'xyzw'[k % 4])

    def worth(n, r):
        return r and r[0] in ('float', 'uint', 'int', 'bool') and any(tk in _PRE_COSTLY for tk in r[1]) and \
            not (n.k == 'un' and n.v == '-') and not (n.k == 'call' and n.v in ('abs', 'uintBitsToFloat',
                                                                             'floatBitsToUint'))

    for m in re.finditer(r'^[^\n]*$', text[a0:b0], re.M):
        line = m.group(0)
        if ';' not in line or line.lstrip().startswith(('//', '#')):
            continue
        eq = re.match(r'^(\s*(?:(?:float|uint|int|bool|vec[234]|uvec[234]|ivec[234]|bvec[234]) )?_[\w.]+ = )(.+);$',
                      line)
        if not eq:
            continue
        rhs_at = a0 + m.start() + len(eq.group(1))
        rhs = eq.group(2)
        root = _pre_parse(rhs)
        if root is None:
            continue

        def rebuild(n):
            out, at = [], n.s
            for c in sorted(n.a, key=lambda c: c.s):
                out.append(rhs[at:c.s])
                out.append(rewrite(c, n.v if n.k in ('bin', 'un', 'call') else None))
                at = c.e
            out.append(rhs[at:n.e])
            return ''.join(out)

        def rewrite(n, parent):
            if n.k == 'paren':
                return '(' + rewrite(n.a[0], parent) + ')'
            if n.k in ('bin', 'tern', 'call', 'un'):
                ctx.ext = False
                r = ctx.prog(n, parent)
                if worth(n, r):
                    read = take(r, False)
                    if read:
                        return _sun_sel('g_ssasrPre', read, rhs[n.s:n.e])
                ctx.ext = True
                r2 = ctx.prog(n, parent)
                ctx.ext = False
                if worth(n, r2) and any(tk in _PRE_EXT for tk in r2[1]):
                    read = take(r2, True)
                    if read:
                        return _sun_sel('g_ssasrPre2', read, rebuild(n))
            return rebuild(n)

        new = rewrite(root, None)
        if new != rhs:
            edits.append((rhs_at, rhs_at + len(rhs), new))
    if not slots and not slots2:
        return text
    for s, e, r in sorted(edits, reverse=True):
        text = text[:s] + r + text[e:]
    top = PRX_BASE + 7 if slots2 else PRE_BASE + 8
    text = re.sub(r'vec4 v\[(\d+)\];(\s*\}\s*g_UboPixel;)',
                  lambda mm: f'vec4 v[{max(int(mm.group(1)), top)}];{mm.group(2)}', text, count=1)
    if slots:
        prog = ';'.join(('f' if t == 'float' else 'u') + ',' + ','.join(toks) for t, toks in slots)
        text = _header_add(text, 'pre=' + prog)
    if slots2:
        prog = ';'.join(('f' if t == 'float' else 'u') + ',' + ','.join(toks) for t, toks in slots2)
        text = _header_add(text, 'prx=' + prog)
    decl = (PRE_DECL if slots else '') + (PRX_DECL if slots2 else '')
    return _sun_verify_finish(insert_globals(text, decl))


# ---------------------------------------------------------------------------------------------------------------------
# pass: clampcensus — where the Xenos clamps change a value (ssasr-nx, 2026-12-01; constant
# 1409, render/draw.cpp ssasr_diag_clamp_census, off)
CLAMPC_DECL = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1409\n#define SPIRV_CROSS_CONSTANT_ID_1409 0u\n#endif\n'
               'const bool g_ssasrClampCensus = SPIRV_CROSS_CONSTANT_ID_1409 != 0u;\n')
CLAMPC_FUNCS = ('bool g_dkClampFired = false;\n'
                'float dk_clamp_census(float x, float lo, float hi) { g_dkClampFired = g_dkClampFired || '
                '!(abs(x) <= hi); return clamp(x, lo, hi); }\n')


def pass_clampcensus(text):
    """Renut's translator clamps every reciprocal and reciprocal square root to +-FLT_MAX (the Xenos' _CLAMP forms):
    clamp(x, -FLT_MAX, FLT_MAX), two FMNMX each. The clamp changes x only for an infinity (the reciprocal of a zero) or a
    NaN. With constant 1409 = 1 (render/draw.cpp ssasr_diag_clamp_census, a test) each such clamp also notes whether it
    did, and a pixel where any did is painted cyan: how often a race needs them. Default 0: as before. Pixel shaders."""
    if 'g_ssasrClampCensus' in text or 'out_var_SV_Target0' not in text:
        return text
    m = re.search(r'\bfloat (_\d+) = uintBitsToFloat\(g_UboShared\.v\[83u\]\.w\);', text)
    if not m:
        return text
    hi = m.group(1)
    lo = re.search(r'\bfloat (_\d+) = -' + hi + ';', text)
    los = {f'-{hi}'} | ({lo.group(1)} if lo else set())
    span = main_span(text)
    if not span:
        return text
    a0, b0 = span
    body = text[a0:b0]
    out, i, n = [], 0, 0
    for mm in re.finditer(r'\bclamp\(', body):
        if mm.start() < i:
            continue
        end = _paren_end(body, mm.start() + 5)
        if end < 0:
            continue
        args = _top_args(body[mm.start() + 6:end - 1])
        if len(args) == 3 and args[2].strip() == hi and args[1].strip() in los:
            out.append(body[i:mm.start()] + f'(g_ssasrClampCensus ? dk_clamp_census({args[0].strip()}, {args[1].strip()}, '
                       f'{hi}) : {body[mm.start():end]})')
            i = end
            n += 1
    if not n:
        return text
    out.append(body[i:])
    body = ''.join(out).rstrip() + ('\n    if (g_ssasrClampCensus && g_dkClampFired)\n    {\n'
                                    '        out_var_SV_Target0 = vec4(0.0, 1.0, 1.0, 1.0);\n    }\n')
    text = text[:a0] + body + text[b0:]
    text = insert_before_main(text, CLAMPC_FUNCS)
    return insert_globals(text, CLAMPC_DECL)


# =====================================================================================================================
# Port 538 (pgr3-nx, 2026-12-03, its shader round): passes checked exact on PGR3's console variants: its
# tools/pgr3_shader_equiv.py (here tools/shader_equiv.py) ran uam's final code of each console variant before and after
# on random inputs (NaN, infinities, -0 and denormals among them) through tools/nvir_equiv.py and compared every written
# bit. Another port checks its own the same way. RENUT_GLSL_OFF=name,... (the shader build's environment; pgr3-nx's
# PGR3_GLSL_OFF too) leaves any pass out of the default. negabs is not exact where uam folds 0 * c (a negative, infinite
# or NaN constant): out of the default here, with tools/glsl_pass_exclude.txt for the shaders a port finds it changes.

def pass_nan7e3(text):
    """dk_clamp7e3 (constant 990: a target the game made 7e3) first turned NaN components to 0 (a compare and a select
    each: 8 instructions in every 3D pixel shader of the scene), then clamped. On Maxwell the clamp alone gives the same
    bits: FMNMX returns the operand that is not NaN (max(NaN, 0) = 0, then min(0, 31.875) = 0) and the alpha's
    saturate (.SAT) flushes NaN to +0. Exact (checked on every console variant)."""
    old = '    c = mix(c, vec4(0.0), isnan(c));\n'
    if 'vec4 dk_clamp7e3(vec4 c)' not in text or old not in text:
        return text
    return text.replace(old, '    // pgr3 nan7e3: NaN -> 0 by the clamp itself (FMNMX / .SAT)\n', 1)


# ---------------------------------------------------------------------------------------------------------------------
# pass: jumpsel (pgr3-nx, 2026-12-15)

class _JumpTree:
    """A jump counter's value as a decision tree: ('k', 23), ('b', atom, tree, tree) with atom the name of a bool."""

    @staticmethod
    def atoms(t, out=None):
        out = [] if out is None else out
        if t[0] == 'b':
            if t[1] not in out:
                out.append(t[1])
            _JumpTree.atoms(t[2], out)
            _JumpTree.atoms(t[3], out)
        return out

    @staticmethod
    def value(t, env):
        while t[0] == 'b':
            t = t[2] if env[t[1]] else t[3]
        return t[1]


def _jump_expr(table, atoms):
    """The shortest condition over 'atoms' (bool variables) that is true exactly where 'table' (a list over their 2^n
    settings, atom k being bit k) is; None when none of the small forms is it."""
    n = len(atoms)
    if all(table):
        return 'true'
    if not any(table):
        return 'false'
    lit = []
    for k in range(n):
        v = [bool(i >> k & 1) for i in range(1 << n)]
        lit += [(atoms[k], v), ('(!' + atoms[k] + ')', [not x for x in v])]
    for e, v in lit:
        if v == table:
            return e
    for a in range(len(lit)):
        for c in range(a + 1, len(lit)):
            for op, f in ((' && ', lambda x, y: x and y), (' || ', lambda x, y: x or y)):
                if [f(x, y) for x, y in zip(lit[a][1], lit[c][1])] == table:
                    return '(' + lit[a][0] + op + lit[c][0] + ')'
    for a in range(len(lit)):
        for c in range(a + 1, len(lit)):
            for d in range(len(lit)):
                for o1, f1 in ((' && ', lambda x, y: x and y), (' || ', lambda x, y: x or y)):
                    for o2, f2 in ((' && ', lambda x, y: x and y), (' || ', lambda x, y: x or y)):
                        if [f2(f1(x, y), z) for x, y, z in zip(lit[a][1], lit[c][1], lit[d][1])] == table:
                            return '((' + lit[a][0] + o1 + lit[c][0] + ')' + o2 + lit[d][0] + ')'
    return None


def pass_jumpsel(text):
    """XenosRecomp's forward jumps inside straight code: a counter (`uint pc = dk_sel(c, 27u, 23u)`), set by one jump,
    looked at by the next blocks (`if (pc <= 23u)`, `bool b = pc <= 25u`, `dk_sel(b, 29u, pc) <= 27u`). Each test is a
    condition over the jumps' own conditions: the counter takes known values only. Here every such condition becomes a
    bool where the counter was set, and each test the shortest expression over those bools that has the same truth table;
    the counter itself then has no reader. An if / else that only sets the counter goes; one that only chooses between
    two plain vectors (names, components, numbers) becomes dk_sel by component. The conditions are pure, so one worked
    out where it was not before changes nothing. Exact."""
    num = r'(\d+)u'

    def body(b):
        if not re.search(r'<= \d+u\b', b) or 'dk_sel(' not in b:
            return b
        trees, bools = {}, {}  # counter: tree; bool: (table, atoms)
        fresh = [0]

        def strip(e):
            e = e.strip()
            while e.startswith('(') and matching(e, 0, '(', ')') == len(e) - 1:
                e = e[1:-1].strip()
            return e

        def args(e):  # the three arguments of a whole dk_sel(...)
            if not e.startswith('dk_sel(') or matching(e, 6, '(', ')') != len(e) - 1:
                return None
            out, depth, at = [], 0, 7
            for i in range(7, len(e) - 1):
                if e[i] in '([':
                    depth += 1
                elif e[i] in ')]':
                    depth -= 1
                elif e[i] == ',' and depth == 0:
                    out.append(e[at:i])
                    at = i + 1
            out.append(e[at:len(e) - 1])
            return [x.strip() for x in out] if len(out) == 3 else None

        def cond_tree(c, yes, no):  # yes where the known bool c holds, else no
            c = strip(c)
            neg = False
            while c.startswith('!'):
                neg, c = not neg, strip(c[1:])
            if c not in bools:
                return None
            table, atoms = bools[c]

            def build(k, i):
                if k == len(atoms):
                    return yes if table[i] != neg else no
                a, z = build(k + 1, i | 1 << k), build(k + 1, i)
                return a if a == z else ('b', atoms[k], a, z)
            return build(0, 0)

        def new_atom(c, pre, ind):
            name = f'dk_j{fresh[0]}'
            fresh[0] += 1
            pre.append(f'{ind}bool {name} = {c};')
            bools[name] = ([False, True], [name])
            return name

        def tree_of(e, pre, ind):  # pre None: no new conditions
            e = strip(e)
            m = re.fullmatch(num, e)
            if m:
                return ('k', int(m.group(1)))
            if e in trees:
                return trees[e]
            a = args(e)
            if not a:
                return None
            yes, no = tree_of(a[1], pre, ind), tree_of(a[2], pre, ind)
            if yes is None or no is None:
                return None
            t = cond_tree(a[0], yes, no)
            if t is None and pre is not None:
                t = cond_tree(new_atom(a[0], pre, ind), yes, no)
            return t

        def test(e):  # `X <= Nu`, `X == Nu`, `X != Nu` of a counter: (table, atoms)
            m = re.fullmatch(r'(.*) (<=|==|!=|<|>|>=) ' + num, strip(e), re.S)
            if not m:
                return None
            t = tree_of(m.group(1), None, '')
            if t is None or t[0] == 'k':
                return None
            atoms, k, op = _JumpTree.atoms(t), int(m.group(3)), m.group(2)
            if len(atoms) > 5:
                return None
            out = []
            for i in range(1 << len(atoms)):
                v = _JumpTree.value(t, {a: bool(i >> j & 1) for j, a in enumerate(atoms)})
                out.append({'<=': v <= k, '==': v == k, '!=': v != k, '<': v < k, '>': v > k, '>=': v >= k}[op])
            # the atoms it does not depend on
            for j in range(len(atoms) - 1, -1, -1):
                if all(out[i] == out[i ^ (1 << j)] for i in range(len(out))):
                    out = [out[i] for i in range(len(out)) if not i >> j & 1]
                    atoms = atoms[:j] + atoms[j + 1:]
            return out, atoms

        plain = re.compile(r'(?:_\d+(?:\.[xyzw]{1,4})?|-?\d+\.\d+(?:e[-+]?\d+)?|\(-\d+\.\d+\)|vec[234]\([^()]*(?:vec2\([^()]*\)\.[xyzw][^()]*)*\))')

        def comps(e, n):  # a plain vector's components, as texts
            e = strip(e)
            if re.fullmatch(r'_\d+', e):
                return [f'{e}.{c}' for c in 'xyzw'[:n]]
            m = re.fullmatch(r'vec' + str(n) + r'\((.*)\)', e, re.S)
            if not m or matching(e, 4, '(', ')') != len(e) - 1:
                return None
            parts, depth, at, inner = [], 0, 0, m.group(1)
            for i, c in enumerate(inner + ','):
                if c == '(':
                    depth += 1
                elif c == ')':
                    depth -= 1
                elif c == ',' and depth == 0:
                    parts.append(inner[at:i].strip())
                    at = i + 1
            out = []
            for q in parts:
                mm = re.fullmatch(r'vec([234])\((-?\d+\.\d+)\)\.([xyzw])', q)
                if mm:
                    q = mm.group(2)
                if not re.fullmatch(r'_\d+\.[xyzw]|-?\d+\.\d+(?:e[-+]?\d+)?|\(-\d+\.\d+\)', q):
                    return None
                out.append(q)
            return out if len(out) == n else None

        lines = b.split('\n')
        out = []
        i = 0
        changed = False
        while i < len(lines):
            line = lines[i]
            ind = line[:len(line) - len(line.lstrip())]
            m = re.fullmatch(r'\s*uint (_\d+) = (.*);', line)
            if m and 'dk_sel(' in m.group(2):
                pre = []
                t = tree_of(m.group(2), pre, ind)
                if t is not None and t[0] == 'b':
                    out += pre
                    trees[m.group(1)] = t
                    out.append(line)
                    i += 1
                    continue
            # `uint V;` then an if / else that only sets it
            m = re.fullmatch(r'\s*uint (_\d+);', line)
            if m and i + 8 < len(lines) and re.fullmatch(r'\s*if \((.*)\)', lines[i + 1]):
                c = re.fullmatch(r'\s*if \((.*)\)', lines[i + 1]).group(1)
                v = m.group(1)
                a1 = re.fullmatch(r'\s*' + v + r' = (.*);', lines[i + 3])
                a2 = re.fullmatch(r'\s*' + v + r' = (.*);', lines[i + 7])
                shape = [lines[i + k].strip() for k in (2, 4, 5, 6, 8)] == ['{', '}', 'else', '{', '}']
                r = test(c) if shape and a1 and a2 else None
                if r:
                    e = _jump_expr(*r)
                    pre = []
                    save, count = dict(bools), fresh[0]
                    t1, t2 = tree_of(a1.group(1), pre, ind), tree_of(a2.group(1), pre, ind)
                    if e and t1 is not None and t2 is not None:
                        key = f'dk_j{fresh[0]}'
                        fresh[0] += 1
                        bools[key] = r
                        t = cond_tree(key, t1, t2)
                        out += pre
                        trees[v] = t
                        out.append(f'{ind}uint {v} = dk_sel({e}, {a1.group(1)}, {a2.group(1)});')
                        i += 9
                        changed = True
                        continue
                    bools.clear()
                    bools.update(save)
                    fresh[0] = count
            m = re.fullmatch(r'\s*bool (_\d+) = (.*);', line)
            if m:
                r = test(m.group(2))
                if r:
                    e = _jump_expr(*r)
                    if e:
                        bools[m.group(1)] = r
                        out.append(f'{ind}bool {m.group(1)} = {e};')
                        i += 1
                        changed = True
                        continue
            m = re.fullmatch(r'(\s*if \()(.*)(\))', line)
            if m:
                r = test(m.group(2))
                e = _jump_expr(*r) if r else None
                if e:
                    line = m.group(1) + e + m.group(3)
                    changed = True
            # `vecN V;` then an if / else that only chooses between two plain vectors, on a bool of a counter
            m = re.fullmatch(r'\s*vec([234]) (_\d+);', line)
            if m and i + 8 < len(lines):
                c = re.fullmatch(r'\s*if \((_\d+)\)', lines[i + 1])
                v, n = m.group(2), int(m.group(1))
                a1 = re.fullmatch(r'\s*' + v + r' = (.*);', lines[i + 3])
                a2 = re.fullmatch(r'\s*' + v + r' = (.*);', lines[i + 7])
                if c and c.group(1) in bools and a1 and a2 and \
                        [lines[i + k].strip() for k in (2, 4, 5, 6, 8)] == ['{', '}', 'else', '{', '}']:
                    p1, p2 = comps(a1.group(1), n), comps(a2.group(1), n)
                    if p1 and p2:
                        parts = [x if x == y else f'dk_sel({c.group(1)}, {x}, {y})' for x, y in zip(p1, p2)]
                        out.append(f'{ind}vec{n} {v} = vec{n}({", ".join(parts)});')
                        i += 9
                        changed = True
                        continue
            out.append(line)
            i += 1
        return '\n'.join(out) if changed else b
    return map_main(text, body)


_SA_TYPES = r'(?:float|vec[234]|int|ivec[234]|uint|uvec[234]|bool|bvec[234])'
_SA_DEF = re.compile(r'^(\s*)(' + _SA_TYPES + r') (_\d+) = (.*);$')
_SA_ATOM = re.compile(r'(?:(_\d+)(?:\.[xyzw]{1,4})?|-?\d+\.\d+(?:e[-+]?\d+)?|-?\d+u?|true|false|'
                      r'(?:vec[234]|uvec[234]|ivec[234])\((?:-?\d+\.\d+(?:e[-+]?\d+)?|-?\d+u?)(?:, (?:-?\d+\.\d+(?:e[-+]?\d+)?|-?\d+u?))*\))')


def pass_selarm(text):
    """The translator's predicated Xenos instructions are selects on the predicate, each keeping the register's old value
    where it does not hold: the world shader's specular is ten of them in a row on one condition (`a1 = sel(c, f(a0),
    a0); a2 = sel(c, g(a1), a1)`: 20 selects a pixel). Where a value V = sel(c, A, B) (A and B plain variables or
    constants, every name in them assigned once) is read inside the true arm of another select on the same condition,
    it is A there, and inside the false arm B: `a2 = sel(c, g(a1), a0)`. guardsel (after it) then sees a1 read only
    where c holds and drops its select: one select is left at the chain's end. Exact: each pixel reads the value it
    read before."""
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    if re.search(r'\b(for|while)\b', body):
        return text
    lines = body.split('\n')
    booleans = set(re.findall(r'\b(?:bool|bvec[234]) (_\d+)\b', text))
    writes = {}
    for i, ln in enumerate(lines):
        for m in re.finditer(r'(?<![\w.])(_\d+)(?:\.[xyzw]+)?\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)', ln):
            writes.setdefault(m.group(1), []).append(i)
    depth_of = []
    d = 0
    for ln in lines:
        s = ln.strip()
        if s == '}':
            d -= 1
        depth_of.append(d)
        if s == '{':
            d += 1
    top = {}
    for i, ln in enumerate(lines):
        m = _SA_DEF.match(ln)
        if m and depth_of[i] == 0:
            top[m.group(3)] = i
    alias = {}
    for v, idx in writes.items():
        if len(idx) == 1:
            m = (re.match(r'^\s*bvec[234] ' + v + r' = bvec[234]\((_\d+)\);$', lines[idx[0]]) or
                 re.match(r'^\s*bool ' + v + r' = (_\d+)(?: && \1)?;$', lines[idx[0]]))
            if m:
                alias[v] = m.group(1)

    def norm(c):
        c = _unparen(c)
        while c in alias:
            c = alias[c]
        return c

    def once(v):
        return len(writes.get(v, [])) == 1

    def atom_ok(e, line_i):
        e = _unparen(e)
        if not _SA_ATOM.fullmatch(e):
            return None
        for n in re.findall(r'(?<![\w.])(_\d+)', e):
            if not once(n) or n not in top or top[n] >= line_i:
                return None
        return e

    count = 0
    changed = True
    while changed:
        changed = False
        defs = {}
        for i, ln in enumerate(lines):
            m = _SA_DEF.match(ln)
            if not m or not once(m.group(3)) or depth_of[i] != 0:
                continue
            expr = _unparen(m.group(4))
            sels = _gs_selects(expr, booleans)
            if len(sels) < 1:
                continue
            cond, ts, fs, (cs, ce) = sels[0]
            if cs != 0 or ce != len(expr):
                continue
            c = norm(cond)
            if not re.fullmatch(r'_\d+', c) or not once(c):
                continue
            ta, fa = atom_ok(expr[ts[0]:ts[1]], i), atom_ok(expr[fs[0]:fs[1]], i)
            if ta is None and fa is None:
                continue
            defs[m.group(3)] = (c, ta, fa, i)
        if not defs:
            break
        for i in range(len(lines)):
            ln = lines[i]
            guard = 0
            while guard < 64:
                guard += 1
                done = False
                for cond, ts, fs, (cs, ce) in sorted(_gs_selects(ln, booleans), key=lambda s: -s[3][0]):
                    c = norm(cond)
                    for (s0, s1), arm in ((ts, 1), (fs, 2)):
                        seg = ln[s0:s1]
                        for v, (vc, ta, fa, di) in defs.items():
                            if vc != c or di >= i:
                                continue
                            rep = ta if arm == 1 else fa
                            if rep is None:
                                continue
                            new = re.sub(r'(?<![\w.])' + v + r'(?![\w])', '(' + rep + ')', seg)
                            if new != seg:
                                ln = ln[:s0] + new + ln[s1:]
                                count += 1
                                done = True
                                break
                        if done:
                            break
                    if done:
                        break
                if not done:
                    break
            if ln != lines[i]:
                lines[i] = ln
                changed = True
    if not count:
        return text
    return text[:a] + '\n'.join(lines) + text[b:]


def pass_negabs(text):
    """The Xenos' way to make a 0 or a never-true predicate, `setp_gt -|r|, 0` (`float((-abs(x)) > 0.0)` and
    `(-_n) > 0.0` with `_n = abs(x)`): -|x| is never above 0 (-0 is not, a NaN compares false), so the compare is
    false at every pixel, and what it feeds folds (the world shader's `float(c30.x > 0.5) * that == 0.0` region test,
    three instructions and a branch, and the selects on it). Exact."""
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    absvars = set()
    for m in re.finditer(r'\bfloat (_\d+) = abs\(', body):
        v = m.group(1)
        if len(re.findall(r'(?<![\w.])' + v + r'(?:\.[xyzw]+)?\s*(?:[-+*/]?=)(?!=)', body)) == 1:
            absvars.add(v)
    n = [0]

    def rep(m):
        n[0] += 1
        return 'false'
    def rep0(m):
        n[0] += 1
        return '0.0'
    # float(...) of it is a literal 0.0 (not float(false): pass preshader would give that a register of its own)
    body = re.sub(r'\bfloat\(\(-abs\((?:[^()]|\([^()]*\))*\)\) > 0\.0\)', rep0, body)
    body = re.sub(r'\(-abs\((?:[^()]|\([^()]*\))*\)\) > 0\.0', rep, body)
    if absvars:
        alt = '|'.join(sorted(absvars))
        body = re.sub(r'\bfloat\(\(-(' + alt + r')\) > 0\.0\)', rep0, body)
        body = re.sub(r'\(-(' + alt + r')\) > 0\.0', rep, body)
    if not n[0]:
        return text
    return text[:a] + body + text[b:]


def pass_dowhile2(text):
    """pass dowhile leaves a `do { ... } while(false)` whose exits break from inside a nested if: the bound vertex
    fetches' format decode (`if (signed) { if (int) { x = ...; break; } ...; break; }`), which uam compiles as a loop
    (PBK, BRK) and whose conditions, constants of the variant once the fetch's type word is (920-923, 980-984), it folds
    only after its loop structure is fixed: the branches stay (vs_CAFD4C85's 101 a vertex). An exit `if (c) { ...; break; }`
    whose body breaks again inside is made if / else recursively: its body as a do's body (its own nested exits nested in
    turn), the rest of ours in the else. The same statements run on each path in the same order. Exact."""
    def convert(body):
        stmts = _statements(body)
        if stmts is None:
            return None
        pieces = []
        for idx, (a, b) in enumerate(stmts):
            st = body[a:b]
            ls = body.rfind('\n', 0, a) + 1
            ind = body[ls:a] if not body[ls:a].strip() else ''
            last = idx == len(stmts) - 1
            if st.strip() == 'break;':
                if not last:
                    return None
                pieces.append(('end', None))
                continue
            if st.startswith('if'):
                p0 = st.index('(')
                p1 = matching(st, p0, '(', ')')
                k = st.index('{', p1)
                e = matching(st, k, '{', '}')
                inner = st[k + 1:e]
                rest = st[e + 1:].strip()
                istmts = _statements(inner)
                if istmts and inner[istmts[-1][0]:istmts[-1][1]].strip() == 'break;' and not rest:
                    head = inner[:istmts[-1][0]]
                    if _breaks_outside_loops(head):
                        sub = convert(inner)
                        if sub is None:
                            return None
                        head = '\n' + sub
                    pieces.append(('exit', (ind, st[:p1 + 1], head)))
                    continue
            if _breaks_outside_loops(st):
                return None
            pieces.append(('stmt', ind + st))
        if any(k == 'end' for k, _ in pieces[:-1]):
            return None
        out = ''
        for kind, val in reversed(pieces):
            if kind == 'end':
                continue
            if kind == 'stmt':
                out = val + '\n' + out
            else:
                ind, cond, head = val
                out = f'{ind}{cond}\n{ind}{{{head.rstrip()}\n{ind}}}\n{ind}else\n{ind}{{\n{out}{ind}}}\n'
        return out

    def body(b):
        pos = 0
        while True:
            m = DO_RE.search(b, pos)
            if not m:
                return b
            open_i = b.index('{', m.end() - 1)
            close_i = matching(b, open_i, '{', '}')
            if close_i < 0:
                return b
            wm = re.match(r'\s*while\s*\(\s*false\s*\)\s*;', b[close_i + 1:])
            if not wm:
                pos = m.end()
                continue
            inner = b[open_i + 1:close_i]
            if re.search(r'\bcontinue\b', inner):
                pos = m.end()
                continue
            new = convert(inner)
            if new is None:
                pos = m.end()
                continue
            ind = m.group(1)
            b = b[:m.start()] + f'\n{ind}{{\n' + new + f'{ind}}}' + b[close_i + 1 + wm.end():]
            pos = m.start()
    return map_main(text, body)


_SW_RE = re.compile(r'\n([ \t]*)switch \((_\d+)\)\n\1\{')


def pass_switchif(text):
    """A `switch (v)` whose every case is a block ending in its only break (no fall-through: the bound vertex fetches'
    format decode) as `if (v == a || v == b) {...} else if ... else {default}`. Mesa lowers a switch to a loop with a
    fall-through flag, which uam keeps whole even when v is a constant of the variant (the fetch's type word, 920-923,
    980-984): its compares fold to `set neu 0 0` and the branches on them stay (vs_CAFD4C85's ~100 a vertex). An if on a
    constant goes in Mesa's own folding. v is read once either way (a variable); the same case runs. Exact."""
    def convert_switch(b, m):
        ind, var = m.group(1), m.group(2)
        open_i = b.index('{', m.end() - 1)
        close_i = matching(b, open_i, '{', '}')
        if close_i < 0:
            return None
        inner = b[open_i + 1:close_i]
        pos = 0
        cases = []  # ([labels], body or None for default)
        labels = []
        is_default = False
        while True:
            mm = re.match(r'\s*(case (\d+)u?:|default:)', inner[pos:])
            if not mm:
                break
            if mm.group(1) == 'default:':
                is_default = True
            else:
                labels.append(mm.group(2) + 'u')
            pos += mm.end()
            nm = re.match(r'\s*\{', inner[pos:])
            if not nm:
                continue  # several labels for one block
            k = pos + nm.end() - 1
            e = matching(inner, k, '{', '}')
            if e < 0:
                return None
            blk = inner[k + 1:e]
            st = _statements(blk)
            if not st or blk[st[-1][0]:st[-1][1]].strip() != 'break;':
                return None
            head = blk[:st[-1][0]]
            if _breaks_outside_loops(head):
                return None
            cases.append((labels, is_default, head))
            labels, is_default = [], False
            pos = e + 1
        if inner[pos:].strip() or labels or not cases:
            return None
        out = ''
        default = [c for c in cases if c[1]]
        plain = [c for c in cases if not c[1]]
        if len(default) > 1:
            return None
        for n, (labs, _, head) in enumerate(plain):
            if not labs:
                return None
            cond = ' || '.join(f'{var} == {lab}' for lab in labs)
            kw = 'if' if n == 0 else 'else if'
            out += f'{ind}{kw} ({cond})\n{ind}{{{head.rstrip()}\n{ind}}}\n'
        if default:
            labs, _, head = default[0]
            extra = ' || '.join(f'{var} == {lab}' for lab in labs)
            if plain:
                out += f'{ind}else\n{ind}{{{head.rstrip()}\n{ind}}}\n'
            else:
                out += f'{ind}{{{head.rstrip()}\n{ind}}}\n'
        return b[:m.start()] + '\n' + out.rstrip('\n') + b[close_i + 1:]

    def body(b):
        pos = 0
        while True:
            m = _SW_RE.search(b, pos)
            if not m:
                return b
            new = convert_switch(b, m)
            if new is None:
                pos = m.end()
                continue
            b = new
            pos = m.start()
    return map_main(text, body)


def pass_vfetchbound(text):
    """The base's pass vfetch (constants 1361 + k: bound fetch k's index, offset and stride, from render/draw.cpp) on
    this port's form of the bound fetch: its index taken from the type word when bit 30 is set (27fd1f28), else the slot's
    `.x`, so the base's `576u + (v[66 + k].x * 4u)` site never matched and every vertex read the offset and stride from
    the shared constants. `g_UboShared.v[66 + k].x / .y / .z` become the base's DK_BF_IDX / OFF / STRIDE (the constant
    when the draw's word has them, else the same read). Vertex shaders only."""
    if 'g_ssasrBF' in text or 'g_UboShared.v[66u].y' not in text or '>> 30u) & 1u) != 0u' not in text:
        return text
    span = main_span(text)
    if not span:
        return text
    a, b = span
    body = text[a:b]
    used = []
    for k in range(16):
        row = 66 + k
        if f'g_UboShared.v[{row}u].y' in body or f'g_UboShared.v[{row}u].z' in body:
            body = body.replace(f'g_UboShared.v[{row}u].x', f'DK_BF_IDX{k}')
            body = body.replace(f'g_UboShared.v[{row}u].y', f'DK_BF_OFF{k}')
            body = body.replace(f'g_UboShared.v[{row}u].z', f'DK_BF_STRIDE{k}')
            used.append(k)
    if not used:
        return text
    decl = ''
    for k in used:
        row = 66 + k
        decl += (f'#ifndef SPIRV_CROSS_CONSTANT_ID_{1361 + k}\n#define SPIRV_CROSS_CONSTANT_ID_{1361 + k} 0u\n#endif\n'
                 f'const uint g_ssasrBF{k} = SPIRV_CROSS_CONSTANT_ID_{1361 + k};\n'
                 f'#define DK_BF_IDX{k} (((g_ssasrBF{k} & 32u) != 0u) ? (64u + (g_ssasrBF{k} & 31u)) : '
                 f'g_UboShared.v[{row}u].x)\n'
                 f'#define DK_BF_OFF{k} (((g_ssasrBF{k} & 64u) != 0u) ? ((g_ssasrBF{k} >> 8u) & 255u) : '
                 f'g_UboShared.v[{row}u].y)\n'
                 f'#define DK_BF_STRIDE{k} (((g_ssasrBF{k} & 64u) != 0u) ? ((g_ssasrBF{k} >> 16u) & 255u) : '
                 f'g_UboShared.v[{row}u].z)\n')
    return insert_before_main(text[:a] + body + text[b:], decl)


_SC_CONST = re.compile(r'^const (?:bool|uint|int|float) (\w+) = ', re.M)


def pass_selconst(text):
    """uam's GLSL front end folds `c ? a : b` on a constant c but not `mix(b, a, c)` (ssasr-nx's finding, its dk_selk):
    a select of pass sel (dk_sel, a mix) or a bvec mix whose condition is made only of the variant's constants (the
    specialization constants' globals and the `const bool _n = (g_x == 2u)` made from them) stays a select at run time,
    and what only its dead side reads stays computed. Such a select is the conditional again, so the front end keeps one
    side. Exact: the side the constant picks."""
    consts = set(_SC_CONST.findall(text))
    if not consts:
        return text

    def const_expr(e):
        e = _unparen(e)
        toks = re.findall(r'[A-Za-z_]\w*', e)
        if not toks:
            return False
        for t in toks:
            if t in ('true', 'false', 'u') or t in consts:
                continue
            return False
        return re.fullmatch(r'[\w\s!&|=<>()+\-*/%^~.]+', e) is not None

    def body(b):
        out, pos = [], 0
        changed = False
        for m in re.finditer(r'(?<![\w.])(dk_sel|mix)\(', b):
            if m.start() < pos:
                continue
            op = m.end() - 1
            cl = matching(b, op, '(', ')')
            if cl < 0:
                continue
            args = _split_args(b[op + 1:cl])
            if len(args) != 3:
                continue
            if m.group(1) == 'dk_sel':
                c, x, y = args
            else:
                mm = re.fullmatch(r'\s*bvec[234]\((.*)\)\s*', args[2])
                if not mm or ',' in mm.group(1):
                    continue
                c, x, y = mm.group(1), args[1], args[0]
            if not const_expr(c):
                continue
            out.append(b[pos:m.start()])
            out.append(f'(({c.strip()}) ? ({x.strip()}) : ({y.strip()}))')
            pos = cl + 1
            changed = True
        if not changed:
            return b
        out.append(b[pos:])
        return ''.join(out)
    def until_fixed(b):
        for _ in range(6):
            nb = body(b)
            if nb == b:
                return b
            b = nb
        return b
    return map_main(text, until_fixed)


_MB_TAP = re.compile(r'\n        if \(true\)\n        \{\n            vec4 _\d+ = texture\(dk_tex_b0, ')
_MB_ELSE = re.compile(r'\n        else\n        \{\n            (_\d+) = ([^;\n]+);\n        \}')
_MB_SHADERS = {'8E42C2E76F489581'}


def pass_mbhalf(text, name=None):
    """pgr3-nx (2026-12-03, the shader round's item 48 and the game menu's Motion blur row; NOT exact unless constant
    1420 is 0): PGR3's motion blur (ps_8E42C2E76F489581, one full-screen draw, 2.6 ms of the London race's GPU frame)
    takes 10 taps along the pixel's motion, 1 to 5 steps of each of its two scales (taps z1 w1 z2 w2 z3 w3 z4 w4 z5 w5,
    each Xenos-predicated `if (true)`), and averages them with the pixel itself, each weighted by its alpha's mark
    (floor(alpha)). Constant 1420 (pgr3_motion_blur): 0 High, the shader as before (every predicate true); 1 Low, the
    five taps w1 z2 w3 z4 w5 not fetched and weighing 0 (their predicate false, the value vec4(0)): z1 w2 z3 w4 z5, both
    scales, every step once; 2 Off, no tap: the pixel alone (its own colour, the average of one)."""
    if not name or name.upper() not in _MB_SHADERS or 'g_pgr3MbMode' in text:
        return text
    taps = [m.start() for m in _MB_TAP.finditer(text)]
    if len(taps) != 10:
        return text
    low_drops = (1, 2, 5, 6, 9)
    out = text
    for k in range(9, -1, -1):  # from the end: the earlier offsets stay
        at = taps[k]
        e = _MB_ELSE.search(out, at)
        nxt = taps[k + 1] if k + 1 < len(taps) else len(out)
        if not e or e.start() > nxt:
            return text
        out = out[:e.start(2)] + 'vec4(0.0)' + out[e.end(2):]
        head = '\n        if (true)'
        if out[at:at + len(head)] != head:
            return text
        cond = 'g_pgr3MbMode == 0u' if k in low_drops else 'g_pgr3MbMode != 2u'
        out = out[:at] + '\n        if (' + cond + ')' + out[at + len(head):]
    decl = ('#ifndef SPIRV_CROSS_CONSTANT_ID_1420\n#define SPIRV_CROSS_CONSTANT_ID_1420 0u\n#endif\n'
            'const uint g_pgr3MbMode = SPIRV_CROSS_CONSTANT_ID_1420;\n\n')
    at = out.find('\nvoid main()')
    if at < 0:
        return text
    return out[:at + 1] + decl + out[at + 1:]


_RAWVIN_HELPERS = """uint dk_rw(uint i)
{
    uvec4 v = (i < 16u) ? ((i < 8u) ? ((i < 4u) ? dk_raw0 : dk_raw1) : ((i < 12u) ? dk_raw2 : dk_raw3)) : ((i < 24u) ? ((i < 20u) ? dk_raw4 : dk_raw5) : ((i < 28u) ? dk_raw6 : dk_raw7));
    uint k = i & 3u;
    return (k < 2u) ? ((k == 0u) ? v.x : v.y) : ((k == 2u) ? v.z : v.w);
}
vec4 dk_rn(vec4 x, float hi, float lo) { return fma(x, vec4(hi), x * lo); }
vec4 dk_vin(uint s)
{
    uint f = s & 255u, w = (s >> 8u) & 31u;
    uint a = dk_rw(w);
    vec4 r;
    if (f <= 4u)
    {
        r = vec4(uintBitsToFloat(a), (f > 1u) ? uintBitsToFloat(dk_rw((w + 1u) & 31u)) : 0.0, (f > 2u) ? uintBitsToFloat(dk_rw((w + 2u) & 31u)) : 0.0, (f > 3u) ? uintBitsToFloat(dk_rw((w + 3u) & 31u)) : 1.0);
    }
    else if (f <= 14u)
    {
        bool four = f >= 10u;
        uint k = four ? (f - 10u) : (f - 5u);
        uint b = four ? dk_rw((w + 1u) & 31u) : 0u;
        if (k == 0u)
        {
            r = vec4(unpackHalf2x16(a), unpackHalf2x16(b));
        }
        else
        {
            vec4 u = vec4(uvec4(a & 65535u, a >> 16u, b & 65535u, b >> 16u));
            vec4 i = vec4(ivec4(int(a << 16u) >> 16, int(a) >> 16, int(b << 16u) >> 16, int(b) >> 16));
            r = (k == 1u) ? dk_rn(u, RN65535) : (k == 2u) ? max(dk_rn(i, RN32767), vec4(-1.0)) : (k == 3u) ? i : u;
        }
        if (!four)
        {
            r.z = 0.0;
            r.w = 1.0;
        }
    }
    else if (f <= 19u)
    {
        vec4 u = vec4(uvec4(a & 255u, (a >> 8u) & 255u, (a >> 16u) & 255u, a >> 24u));
        vec4 i = vec4(ivec4(int(a << 24u) >> 24, int(a << 16u) >> 24, int(a << 8u) >> 24, int(a) >> 24));
        r = (f == 15u || f == 19u) ? dk_rn(u, RN255) : (f == 16u) ? max(dk_rn(i, RN127), vec4(-1.0)) : (f == 17u) ? i : u;
        if (f == 19u)
        {
            r = r.zyxw;
        }
    }
    else if (f == 20u)
    {
        vec4 u = vec4(uvec4(a & 1023u, (a >> 10u) & 1023u, (a >> 20u) & 1023u, a >> 30u));
        r = vec4(dk_rn(u, RN1023).xyz, dk_rn(u, RN3).w);
    }
    else
    {
        vec4 i = vec4(ivec4(int(a << 22u) >> 22, int(a << 12u) >> 22, int(a << 2u) >> 22, int(a) >> 30));
        r = max(vec4(dk_rn(i, RN511).xyz, i.w), vec4(-1.0));
    }
    return r;
}
"""


def _rawvin_helpers():
    import struct

    def f32(x):
        return struct.unpack('<f', struct.pack('<f', x))[0]

    def rn(m):
        d = int(m.group(1))
        hi = f32(1.0 / d)
        return f'{hi!r}, {f32(1.0 / d - hi)!r}'
    return re.sub(r'\bRN(\d+)\b', rn, _RAWVIN_HELPERS)


def pass_rawvin(text):
    """pgr3-nx (2026-12-15, pgr3_gpu_raw_vertex_inputs; constants 1430 + location, 0: as before): Maxwell fetches two vertex
    attributes a clock whatever their size, and everything else of a vertex shader up to ~250 instructions costs nothing
    beside that (measured: 1 to 2 inputs 1.28 clocks a vertex, 4 2.34, 8 4.54; outputs and arithmetic free). A vertex of
    28 bytes in 8 attributes is 2 of 16 raw bytes, and the shader takes its elements out of them: constant 1430 + location
    is the element's format (bits 0-7) and its first 32-bit word among the raw ones (8-12), bit 31 set; the raw attributes
    are the shader's inputs after its own (render/pipeline.cpp AddRawVertexInputs, plume_deko3d's pipeline). The same bits
    as the GPU's own fetch: integers are exact floats, a normalised one is x / d correctly rounded (fma(x, hi, x * lo) with
    hi + lo = 1 / d: every value of every width checked), halves by the GPU's conversion."""
    if 'dk_vin(' in text:
        return text
    head = re.search(r'^// banjo-dk .*\bvin=([0-9,]+)', text, re.M)
    if not head:
        return text
    vin = [int(x) for x in head.group(1).split(',')]
    inputs = re.findall(r'^layout\(location = (\d+)\) in (\w+) (in_var_\w+);', text, re.M)
    if len(vin) < 3 or len(vin) + 8 > 32 or sorted(int(a) for a, _, _ in inputs) != list(range(len(vin))):
        return text
    inputs = [(vin[int(a)], n) for a, t, n in inputs if t == 'vec4']
    at = text.find('\nvoid main()\n{\n')
    if len(inputs) < 3 or at < 0:
        return text
    body = text[at:]
    decls = text[:at]
    if any(len(re.findall(r'\b' + n + r'\b', decls)) != 1 for _, n in inputs):  # read outside main
        return text
    decl = ''.join(f'#ifndef SPIRV_CROSS_CONSTANT_ID_{1430 + l}\n#define SPIRV_CROSS_CONSTANT_ID_{1430 + l} 0u\n#endif\n'
                   f'const uint g_rv{l} = SPIRV_CROSS_CONSTANT_ID_{1430 + l};\n' for l, _ in sorted(inputs))
    decl += ''.join(f'layout(location = {len(vin) + r}) in uvec4 dk_raw{r};\n' for r in range(8))
    load = ''
    for l, n in inputs:
        body = re.sub(r'\b' + n + r'\b', f'dk_i{l}', body)
        load += (f'    vec4 dk_i{l};\n    if (g_rv{l} != 0u)\n    {{\n        dk_i{l} = dk_vin(g_rv{l});\n    }}\n'
                 f'    else\n    {{\n        dk_i{l} = {n};\n    }}\n')
    start = len('\nvoid main()\n{\n')
    return decls + '\n' + decl + _rawvin_helpers() + body[:start] + load + body[start:]


SHADER_ROUND = ['nan7e3', 'selarm', 'negabs', 'dowhile2', 'switchif', 'vfetchbound']  # port 538 (pgr3-nx's round; selconst: tried, not kept)
PASSES = [
    ('scalecodes', pass_scalecodes),
    ('scale1', pass_scale1),
    ('fragscale', pass_fragscale),
    ('alpha', pass_alpha),
    ('tess', pass_tess),
    ('fetchspec', pass_fetchspec),
    ('bonerow', pass_bonerow),
    ('vszero', pass_vszero),
    ('vsout', pass_vsout),
    ('pszero', pass_pszero),
    ('negabs', pass_negabs),  # port 538 (pgr3-nx): before pred
    ('pred', pass_pred),
    ('predmul', pass_predmul),
    ('sext', pass_sext),
    ('bool01', pass_bool01),
    ('sel', pass_sel),
    ('alphamask', pass_alphamask),
    ('earlyhoist', pass_earlyhoist),
    ('ifmerge', pass_ifmerge),
    ('switchif', pass_switchif),  # port 538 (pgr3-nx): before dowhile
    ('dowhile', pass_dowhile),
    ('dowhile2', pass_dowhile2),  # port 538 (pgr3-nx): after dowhile
    ('selsame', pass_selsame),
    ('deadcomp', pass_deadcomp),
    ('selarm', pass_selarm),  # port 538 (pgr3-nx): before guardsel
    ('guardsel', pass_guardsel),
    ('lightbranch', pass_lightbranch),
    ('maskgate', pass_maskgate),  # port 1182 (mf2_nx): listed shaders only; constant 911, as lightbranch
    ('nullps', pass_nullps),
    ('txq', pass_txq),
    ('earlyz', pass_earlyz),
    ('gpr32', pass_gpr32),
    ('mingprs', pass_mingprs),  # port 1206 (fh1-nx)
    ('bonesel', pass_bonesel),
    ('aw4', pass_aw4),
    ('skinonce', pass_skinonce),
    ('samplerk', pass_samplerk),  # vivapinata-nx (2026-11-12): the shader round, before plainfetch and fetchconv
    ('plainfetch', pass_plainfetch),  # sasrt-nx (2026-11-08): the GPU round, constant 926
    ('fetchconv', pass_fetchconv),  # sasrt-nx (2026-11-09): the fifth GPU round, constants 950-957
    ('pcfgather', pass_pcfgather),  # port 1173 (mf2_nx): bit 14 of constants 950-957 / 1308-1315 (0: as before; A/B 1002)
    ('onex', pass_onex),  # sasrt-nx (2026-11-08): the GPU round, constant 926 bit 31
    ('chaininline', pass_chaininline),  # port 2007 (scconv-nx): before onexsize and the others that read the chain
    ('onexsize', pass_onexsize),  # vivapinata-nx (2026-11-12): the shader round, after onex
    ('scalespec', pass_scalespec),  # ssasr-nx (2026-11-30): the shader census, constants 1350-1355 (A/B 307)
    ('sizert', pass_sizert),  # ssasr-nx (2026-11-30): the shader census, constant 1360 bit 0 (A/B 312)
    ('porigin', pass_porigin),  # ssasr-nx (2026-11-30): the shader census, constant 1378 (A/B 313)
    ('layers', pass_layers),  # ssasr-nx (2026-12-01): the Sunshine Tour work, constant 1400 (A/B 330)
    ('scaledsize', pass_scaledsize),  # ssasr-nx (2026-12-01): constants 1401, 1402, 1404 (A/B 332)
    ('rcptab', pass_rcptab),  # ssasr-nx (2026-12-01): constants 1401, 1402, 1405 (A/B 333); after scaledsize
    ('noearly', pass_noearly),  # vivapinata-nx (2026-11-12): the shader round, constant 976 (A/B 151)
    ('earlykill', pass_earlykill),  # vivapinata-nx (2026-11-12): the shader round, constant 977 (A/B 152)
    ('facesign', pass_facesign),  # sasrt-nx (2026-11-08): the GPU round, constant 928
    ('clipspec', pass_clipspec),  # sasrt-nx (2026-11-08): the second GPU round, constant 929
    ('nofxaa', pass_nofxaa),  # sasrt-nx (2026-11-08): sasrt_smaa_replaces_fxaa, constant 930
    ('vsepi', pass_vsepi),  # sasrt-nx (2026-11-08): the third GPU round, constant 932
    ('stack3d', pass_stack3d),  # sasrt-nx (2026-11-08): the third GPU round, constants 934-936
    ('fetchendian', pass_fetchendian),  # sasrt-nx (2026-11-08): the third GPU round, constants 937-939
    ('vfetch', pass_vfetch),  # ssasr-nx (2026-11-30): the shader census, constants 1361-1377, 980-984, 1389-1395 (A/B 308-311)
    ('vfetchbound', pass_vfetchbound),  # port 538 (pgr3-nx's vfetchpgr3): the older XDK's bound-fetch form, after vfetch
    ('expfmt', pass_expfmt),  # sasrt-nx (2026-11-08): the third GPU round, constants 940-943
    ('expflat', pass_expflat),  # port 1143 (cars2-nx): after expfmt, before expwin (nothing left for it there)
    ('logrsqabs', pass_logrsqabs),  # asura-nx: avoid NaN on negative log2/inversesqrt inputs (ASURA_LOG_RSQ_ABS=1)
    ('vskill', pass_vskill),  # vivapinata-nx (2026-11-03): last
    ('expwin', pass_expwin),  # sasrt-nx (2026-11-08): the fourth GPU round, constant 944
    ('expparts', pass_expparts),  # sasrt-nx (2026-11-09): an EXPERIMENT, constant 945 (0: as before)
    ('twinsel', pass_twinsel),  # banjo-nx (2026-11-23): the listed pixel shaders (tools/twinsel_shaders.txt), no constant
    ('fixed16bias', pass_fixed16bias),  # asura-nx: fmt 5 ColorExpBias [-32, 32] clamp when 927 == 2 (ASURA_GLSL_FIXED16_BIAS=1)
    ('rcpzero', pass_rcpzero),  # S4ep2-XBLA-nx (after its 0.5.1): S4EP2_GLSL_RCPZERO=1 only, no constant
    ('logclamp', pass_logclamp),  # port 1228 (fh1-nx's fltclamp, its exact half): no constant; before clampcensus
    ('preshader', pass_preshader),  # ssasr-nx (2026-12-01): constants 1406 (A/B 334) and 1408; before fltneg
    ('clampcensus', pass_clampcensus),  # ssasr-nx (2026-12-01): constant 1409, a test (off); before fltneg
    ('fltneg', pass_fltneg),  # ssasr-nx (2026-12-01): constant 1403 (A/B 331), both stages
    ('selconst', pass_selconst),  # port 538 (pgr3-nx): exact but +0.63 % pixel code: not in DEFAULT
    ('clamp7e3', pass_clamp7e3),  # dishonored-nx (2026-10-31; port 106): constant 990, the last pixel pass
    ('nan7e3', pass_nan7e3),  # port 538 (pgr3-nx): after clamp7e3
    ('jumpsel', pass_jumpsel),  # pgr3-nx (2026-12-15): the jump counters' tests, no constant
    ('mbhalf', pass_mbhalf),  # pgr3-nx (2026-12-03): the motion blur's half taps, constant 1420 (0: as before)
    ('pwl_exact', pass_pwl_exact),  # watchdogs-nx 3c02292f: bit-exact PWL decode / encode (RENUT_GLSL_PWL_EXACT=0: off)
    ('dmc_pwl_fast', pass_dmc_pwl_fast),  # dmc_devil-nx: DMC_GLSL_PWL_FAST=1 only (NOT exact), no constant
    ('rawvin', pass_rawvin),  # pgr3-nx (2026-12-15): vertex elements out of raw 16-byte inputs, constants 1430-1461
    ('invariant', pass_invariant),  # dishonored-nx (2026-10-30; port 100): vertex shaders, no constant
]
# banjo-nx (2026-10-21): scaled targets (648p / 900p): scale1 and fragscale (1x only) are not in the default.
# Port 538: selconst (exact, +0.63 % pixel code on PGR3) and negabs (not exact where uam folds 0 * c) are not either.
DEFAULT = ','.join(name for name, _ in PASSES if name not in ('scale1', 'fragscale', 'selconst', 'negabs'))
# pgr3-nx runs negabs too, checked on its own shaders (its tools/glsl_pass_exclude.txt lists the eight it would change): not exact for
# every game (0 * c for a negative, infinite or NaN constant c), so the base leaves it out of the default (port 794). mbhalf acts on
# pgr3-nx's motion blur shader alone (its names in _MB_SHADERS).
# Port 538 (pgr3-nx): RENUT_GLSL_OFF=name,... (or pgr3-nx's PGR3_GLSL_OFF) leaves any pass out of the default.
_GLSL_OFF = set(p for v in ('RENUT_GLSL_OFF', 'PGR3_GLSL_OFF') for p in os.environ.get(v, '').split(',') if p)
if _GLSL_OFF:
    DEFAULT = ','.join(n for n in DEFAULT.split(',') if n not in _GLSL_OFF)


# The passes for one stage only.
# vivapinata-nx (2026-11-12): samplerk, plainfetch, fetchconv, onex and onexsize act on both stages (vertex shaders'
# fetches through constant 975, render/draw.cpp SasrtPlainFetchMask's vs_entry).
STAGE_OF = {'earlykill': 'frag', 'noearly': 'frag', 'facesign': 'frag', 'clipspec': 'vert', 'nofxaa': 'frag',
            'vsepi': 'vert', 'expwin': 'vert', 'expparts': 'vert', 'stack3d': 'frag', 'fetchendian': 'vert', 'expfmt': 'vert', 'skinonce': 'vert', 'bonesel': 'vert', 'aw4': 'vert', 'lightbranch': 'frag', 'nullps': 'frag', 'gpr32': 'frag', 'earlyz': 'frag', 'txq': 'frag', 'alpha': 'frag', 'alphamask': 'frag', 'earlyhoist': 'frag', 'tess': 'vert', 'vsout': 'vert', 'vszero': 'vert', 'pszero': 'frag', 'fixed16bias': 'frag'}
STAGE_OF['chaininline'] = 'frag'  # port 2007 (scconv-nx)
STAGE_OF['mingprs'] = 'frag'  # port 1206 (fh1-nx)
STAGE_OF['pwl_exact'] = 'frag'  # watchdogs-nx 3c02292f
STAGE_OF['expflat'] = 'vert'  # port 1143 (cars2-nx)
STAGE_OF['pcfgather'] = 'frag'  # port 1173 (mf2_nx): the conversion words are the pixel shader's
STAGE_OF['maskgate'] = 'frag'  # port 1182 (mf2_nx)
STAGE_OF['rawvin'] = 'vert'  # pgr3-nx (2026-12-15)
STAGE_OF['invariant'] = 'vert'  # dishonored-nx (port 100)
STAGE_OF['clamp7e3'] = 'frag'  # dishonored-nx (port 106)
STAGE_OF['jumpsel'] = 'frag'  # pgr3-nx (2026-12-15)
STAGE_OF['mbhalf'] = 'frag'  # pgr3-nx (2026-12-03)
STAGE_OF['twinsel'] = 'frag'  # banjo-nx (2026-11-23)
STAGE_OF['rcpzero'] = 'frag'  # S4ep2-XBLA-nx
STAGE_OF['dmc_pwl_fast'] = 'frag'  # dmc_devil-nx
STAGE_OF['nan7e3'] = 'frag'  # port 538 (pgr3-nx)
STAGE_OF['vfetchbound'] = 'vert'  # port 538 (pgr3-nx)
STAGE_OF['scalespec'] = 'frag'  # ssasr-nx (2026-11-30): the words are the pixel shader's fetches'
STAGE_OF['vfetch'] = 'vert'  # ssasr-nx (2026-11-30): bound fetches are the vertex shader's
STAGE_OF['sizert'] = 'frag'  # ssasr-nx (2026-11-30): constant 1360 is set for the pixel shader
STAGE_OF['porigin'] = 'frag'  # ssasr-nx (2026-11-30): constant 1378 is set for the pixel shader
STAGE_OF['layers'] = 'frag'  # ssasr-nx (2026-12-01): the pixel shader's fetches
STAGE_OF['scaledsize'] = 'frag'  # ssasr-nx (2026-12-01): entries 64 + k are the pixel stage's
STAGE_OF['rcptab'] = 'frag'  # ssasr-nx (2026-12-01)
STAGE_OF['clampcensus'] = 'frag'  # ssasr-nx (2026-12-01)
STAGE_OF['preshader'] = 'frag'  # ssasr-nx (2026-12-01): the pixel constant buffer's 257-264


_ROUND_EXCLUDE_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'glsl_pass_exclude.txt')
_ROUND_EXCLUDE = None


def _round_exclusions():
    """Port 538 (pgr3-nx's pgr3_round_exclude.txt): tools/glsl_pass_exclude.txt, `pass HASH` a line: a pass left out for
    that shader (the 16-hex hash), where tools/shader_equiv.py found a console variant whose bits it changed (pass
    negabs: the compiler folds 0 * c to 0, which is not 0 * c for a negative, infinite or NaN constant). A port keeps
    its own list; the base's is empty."""
    global _ROUND_EXCLUDE
    if _ROUND_EXCLUDE is None:
        _ROUND_EXCLUDE = {}
        if os.path.isfile(_ROUND_EXCLUDE_PATH):
            for line in open(_ROUND_EXCLUDE_PATH, encoding='utf-8'):
                parts = line.split('#')[0].split()
                if len(parts) == 2:
                    _ROUND_EXCLUDE.setdefault(parts[1].upper(), set()).add(parts[0])
    return _ROUND_EXCLUDE


def optimise(text, passes=DEFAULT, stage=None, name=None):
    """stage: 'vert' or 'frag' (from the text when not given: a vertex shader writes gl_Position). name: the shader's
    hash (the gpr32 pass's list)."""
    names = [p for p in passes.split(',') if p] if isinstance(passes, str) else list(passes)
    if stage is None:
        stage = 'vert' if re.search(r'\bgl_Position\b', text) else 'frag'
    skip = _round_exclusions().get(name.upper(), ()) if name else ()
    for pname, fn in PASSES:
        if pname in names and STAGE_OF.get(pname, stage) == stage and pname not in skip:
            if fn is pass_vskill:  # port 635: the stage
                text = fn(text, stage)
            else:
                text = fn(text, name) if fn in (pass_gpr32, pass_mingprs, pass_lightbranch, pass_maskgate, pass_nullps, pass_skinonce, pass_nofxaa,
                                                pass_noearly, pass_twinsel, pass_mbhalf) else fn(text)
    return text


UAM = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'out', 'deko3d_tools', 'uam-build',
                   'uam' + ('.exe' if os.name == 'nt' else ''))  # port 637


def check_one(item):
    """uam compiles the shader's default variant (and with the alpha test's function 7 and 8): '' or the error."""
    import subprocess
    import tempfile
    name, text = item
    stage = 'frag' if name.startswith('ps_') else 'vert'
    variants = [text]
    if 'SPIRV_CROSS_CONSTANT_ID_903' in text:
        nl = text.find('\n') + 1
        variants += [text[:nl] + f'#define SPIRV_CROSS_CONSTANT_ID_903 {f}u\n' + text[nl:] for f in (7, 8)]
    with tempfile.TemporaryDirectory() as tmp:
        for k, v in enumerate(variants):
            src = os.path.join(tmp, f'v{k}.glsl')
            out = os.path.join(tmp, f'v{k}.dksh')
            with open(src, 'w', encoding='utf-8', newline='\n') as f:
                f.write(v)
            r = subprocess.run([UAM, '-s', stage, '-o', out, src], capture_output=True, text=True)
            if r.returncode != 0 or not os.path.isfile(out):
                return name, (r.stdout + r.stderr).strip()[:300]
    return name, ''


# dmc_devil-nx (4858b474, Phase 3: "parallel deko3d_glsl_opt.py"; its 35,734 shaders): without --check, each shader read,
# optimised and written by a worker process (--jobs of them) instead of all of them in this one, one after another, held
# in memory. Each shader's text depends on its own source alone (optimise), so every output file is the same.
# DMC_GLSL_OPT_PROCESSES=0, --check or --jobs 1: as before.
PROCESSES = os.environ.get('DMC_GLSL_OPT_PROCESSES', '1') != '0'


def _opt_file(item):
    src_dir, out_dir, name, passes = item
    with open(os.path.join(src_dir, name), encoding='utf-8') as f:
        text = f.read()
    out = optimise(text, passes, 'frag' if name.startswith('ps_') else 'vert', name[3:19])
    with open(os.path.join(out_dir, name), 'w', encoding='utf-8', newline='\n') as f:
        f.write(out)
    return 1
def _optimise_one(item):
    name, text, passes = item
    return optimise(text, passes, 'frag' if name.startswith('ps_') else 'vert', name[3:19])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--in', dest='src')
    ap.add_argument('--out')
    ap.add_argument('--passes', default=DEFAULT)
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--check', action='store_true',
                    help='compile each output with uam; a shader that fails keeps its text as it came in')
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) - 2))
    a = ap.parse_args()
    if a.list:
        for name, fn in PASSES:
            print(f'{name}: {(fn.__doc__ or "").split(".")[0].strip()}')  # a pass may have no docstring
        return 0
    os.makedirs(a.out, exist_ok=True)
    if PROCESSES and not a.check and a.jobs > 1:  # dmc_devil-nx
        import concurrent.futures
        names = [n for n in sorted(os.listdir(a.src)) if re.fullmatch(r'(vs|ps)_[0-9A-F]{16}\.glsl', n)]
        with concurrent.futures.ProcessPoolExecutor(max_workers=a.jobs) as ex:
            done = sum(ex.map(_opt_file, ((a.src, a.out, n, a.passes) for n in names), chunksize=64))
        if done != len(names):
            print(f'deko3d_glsl_opt: {done} of {len(names)} shaders written')
            return 1
        print(f'deko3d_glsl_opt: {len(names)} shaders, passes {a.passes} -> {a.out}')
        return 0
    sources = {}
    texts = {}
    for name in sorted(os.listdir(a.src)):
        if not re.fullmatch(r'(vs|ps)_[0-9A-F]{16}\.glsl', name):
            continue
        sources[name] = open(os.path.join(a.src, name), encoding='utf-8').read()
    # ssasr-nx (2026-11-30): the passes over the shaders in --jobs processes (one process took hours for 6,748 shaders);
    # port 461: in this process with DMC_GLSL_OPT_PROCESSES=0 or --jobs 1, as before
    names = list(sources)
    if PROCESSES and a.jobs > 1:
        import concurrent.futures
        with concurrent.futures.ProcessPoolExecutor(a.jobs) as ex:
            for name, text in zip(names, ex.map(_optimise_one, [(n, sources[n], a.passes) for n in names], chunksize=16)):
                texts[name] = text
    else:
        for name in names:
            texts[name] = _optimise_one((name, sources[name], a.passes))
    failed = []
    if a.check:
        import concurrent.futures
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
            for name, err in ex.map(check_one, texts.items()):
                if err:
                    failed.append(name)
                    if len(failed) <= 10:
                        print(f'  {name}: uam failed, kept as it was: {err}')
                    texts[name] = sources[name]
    for name, out in texts.items():
        with open(os.path.join(a.out, name), 'w', encoding='utf-8', newline='\n') as f:
            f.write(out)
    print(f'deko3d_glsl_opt: {len(texts)} shaders, passes {a.passes} -> {a.out}' +
          (f' ({len(failed)} kept as they were: uam failed)' if a.check else ''))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
