#!/usr/bin/env python3
"""banjo-nx (deko3d renderer, docs/deko3d-renderer.md section 5): the DKSH cache, compiled on the PC.

    python tools/deko3d_variant_cache.py [--list pipeline_list.bin] [--variants deko3d_variants.txt]
        [--glsl out/deko3d_shaders/glsl] [--out deko3d_shaders.bin] [--merge existing.bin] [--jobs 12]

The variants come from Renut's pipeline lists (renut_pipeline_list, render/pipeline.cpp: every pipeline a draw needed,
the key with its shaders' hashes) or from banjo_deko3d_variant_log ("vs <HASH> ps <HASH> id=value ...", one line a
graphics pipeline). A list key's constants are what Build gives it: 1000 + N for each bool of bool_mask (its value
from bool_values), 900 = blend_skip, 901 = output_trim and 903 = alpha_func when not 0; a specialised key adds its
generic one (no bools, no alpha function),
which draws while the specialised pipeline is built. For each stage the text is what plume_deko3d's loadVariant compiles: the shader's GLSL with
"#define SPIRV_CROSS_CONSTANT_ID_<id> <value>u" after its first line for each constant the GLSL has whose value differs
from its default (ids ascending); the key is FNV-1a 64 of that text. Each unique text is compiled by uam (the PC build
of thirdparty/uam, the same patches as the console's) and written in the cache's format (banjo_renut_deko3d.cpp):
"BDKC", version 1, the 16-byte compiler tag, then records (u64 key, u32 size, DKSH). The console reads it next to the
NRO and adds what it compiles itself. Game data: the build tree and the SD card only.
"""
import argparse
import concurrent.futures
import hashlib  # port 722
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NO_HALVES = True  # ssasr-nx (2026-11-30): --no-census-halves; port 461: the base's default (--census-halves adds them)
BATCH_OFF = False  # ssasr-nx (2026-12-01): --census-batch-off
UAM = os.path.join(ROOT, 'out', 'deko3d_tools', 'uam-build', 'uam' + ('.exe' if os.name == 'nt' else ''))  # port 637
TAG = b'uam110-sw8-bnx7\0'  # banjo_renut_deko3d.cpp kCacheTag (16 bytes with its terminator) (bnx5: port 521, uam patch 9; bnx6: port 535, uam patch 10; bnx7: port 612, uam patch 14)
CHECKPOINT_HEAD = b'BDKC' + struct.pack('<I', 1) + TAG  # port 1134: a version 1 cache's head (write_cache)
DEFINE_RE = re.compile(r'#define SPIRV_CROSS_CONSTANT_ID_(\d+) (\S+)')


def _fnv_lib():
    """ssasr-nx (2026-11-30): out/fnv1a64.dll (tools/fnv1a64.c, built here with clang when it is not there) does the
    same hash 80 times faster; without it, the loop below."""
    import ctypes
    dll = os.path.join(ROOT, 'out', 'fnv1a64.dll')
    if not os.path.isfile(dll):
        clang = 'C:/devkitPro/msys2/clang64/bin/clang.exe'
        if os.path.isfile(clang):
            import subprocess
            subprocess.run([clang, '-O2', '-shared', os.path.join(ROOT, 'tools', 'fnv1a64.c'), '-o', dll],
                           capture_output=True)
    if not os.path.isfile(dll):
        return None
    try:
        lib = ctypes.CDLL(dll)
    except OSError:
        return None
    lib.fnv1a64.restype = ctypes.c_uint64
    lib.fnv1a64.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    return lib


_FNV = None


def fnv1a64(data):
    global _FNV
    if _FNV is None:
        _FNV = _fnv_lib() or False
    if _FNV:
        return _FNV.fnv1a64(bytes(data), len(data))
    h = 0xcbf29ce484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def c_strtoul(text):
    """strtoul(text, nullptr, 0) as plume_deko3d's parseSpecDefaults reads a default ("0u", "2u")."""
    m = re.match(r'\s*(0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)', text)
    if not m:
        return 0
    return int(m.group(1), 0) & 0xFFFFFFFF


def spec_defaults(glsl):
    return sorted({int(m.group(1)): c_strtoul(m.group(2)) for m in DEFINE_RE.finditer(glsl)}.items())


def variant_defines(defaults, spec):
    defines = ''
    for cid, default in defaults:
        if cid in spec and spec[cid] != default:
            defines += f'#define SPIRV_CROSS_CONSTANT_ID_{cid} {spec[cid]}u\n'
    return defines


def variant_text(glsl, defines):
    if not defines:
        return glsl
    nl = glsl.find('\n')
    if nl < 0:
        return glsl
    return glsl[:nl + 1] + defines + glsl[nl + 1:]


import threading

THREAD_DIRS = {}
THREAD_LOCK = threading.Lock()

def get_thread_dir():
    tid = threading.get_ident()
    with THREAD_LOCK:
        if tid not in THREAD_DIRS:
            base = os.environ.get('TEMP') or tempfile.gettempdir()
            td = os.path.join(base, f'uam_worker_{os.getpid()}_{tid}')  # renut-ultimate: per process too
            os.makedirs(td, exist_ok=True)
            THREAD_DIRS[tid] = td
        return THREAD_DIRS[tid]


def compile_one(item):
    key, stage, text = item
    if callable(text):
        text = text()
    tmp = get_thread_dir()
    src = os.path.join(tmp, 'v.glsl')
    out = os.path.join(tmp, 'v.dksh')
    try:
        if os.path.isfile(out):
            os.remove(out)
    except OSError:
        pass
    with open(src, 'wb') as f:
        f.write(text)
    r = subprocess.run([UAM, '-s', stage, '-o', out, src], capture_output=True, text=True)
    if r.returncode != 0 or not os.path.isfile(out):
        return key, None, (r.stdout + r.stderr).strip()[:300]
    return key, open(out, 'rb').read(), ''


def read_cache(path):
    entries = {}
    if not path or not os.path.isfile(path):
        return entries
    data = open(path, 'rb').read()
    version = struct.unpack_from('<I', data, 4)[0] if len(data) >= 24 else 0
    if data[:4] != b'BDKC' or data[8:24] != TAG or version not in (1, 2):
        print(f'deko3d_variant_cache: {path} is another compiler\'s cache: not merged')
        return entries
    # As LoadCache (banjo_renut_deko3d.cpp): records up to the first that is not whole (its size past the end, or its
    # data not a DKSH: an append the console did not finish).
    # ssasr-nx (2026-12-02): version 2 (a zstd dictionary after the head; a record's data a DKSH or a zstd frame made
    # against it): the frames unpacked here, so the entries are DKSH either way.
    at, zdict = 24, None
    if version == 2:
        dsz = struct.unpack_from('<I', data, 24)[0]
        zdict = zstd_dict(data[28:28 + dsz])
        at = 28 + dsz
    while at + 16 <= len(data):
        key, size = struct.unpack_from('<QI', data, at)
        body = data[at + 12:at + 12 + size]
        if at + 12 + size > len(data) or not ((body[:4] == b'DKSH' and size >= 64) or
                                               (body[:4] == ZSTD_MAGIC and size >= 16 and zdict is not None)):
            print(f'deko3d_variant_cache: {path}: {len(data) - at} bytes after the last whole record left out')
            break
        entries[key] = body if body[:4] == b'DKSH' else zstd_unpack(body, zdict)
        at += 12 + size
    return entries


# ssasr-nx (2026-12-02): the version 2 cache's frames (Python 3.14's
# compression.zstd; banjo_renut_deko3d.cpp kZstdMagic).
ZSTD_MAGIC = bytes.fromhex('28b52ffd')
ZSTD_DICT_MAGIC = bytes.fromhex('37a430ec')


def zstd_dict(content):
    # Port 1169 (clos2-nx, jetstrike94, 2026-12-26): a trained dictionary starts with zstd's own magic; any other bytes are a
    # raw one (a page's, made from the player's shaders), which ZstdDict refuses unless told. The NRO's zstd takes both.
    from compression import zstd
    return zstd.ZstdDict(bytes(content), is_raw=bytes(content[:4]) != ZSTD_DICT_MAGIC)


def zstd_unpack(frame, zdict):
    from compression import zstd
    return zstd.decompress(frame, zstd_dict=zdict)


def write_cache(path, entries, dict_bytes=None, level=19, jobs=8):
    """The cache file (LoadCache's form): version 1 (raw records), or with dict_bytes version 2: the dictionary after
    the head, each record one zstd frame made against it at `level` (raw where the frame would not be smaller)."""
    keys = sorted(entries)
    if dict_bytes is None:
        out = bytearray(b'BDKC' + struct.pack('<I', 1) + TAG)
        for key in keys:
            out += struct.pack('<QI', key, len(entries[key])) + entries[key]
    else:
        from compression import zstd
        zdict = zstd_dict(dict_bytes)

        def pack(key):
            frame = zstd.compress(entries[key], level=level, zstd_dict=zdict)
            return frame if len(frame) < len(entries[key]) else entries[key]
        with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
            bodies = list(ex.map(pack, keys))
        out = bytearray(b'BDKC' + struct.pack('<I', 2) + TAG + struct.pack('<I', len(dict_bytes)) + bytes(dict_bytes))
        for key, body in zip(keys, bodies):
            out += struct.pack('<QI', key, len(body)) + body
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    open(path + '.tmp', 'wb').write(out)
    os.replace(path + '.tmp', path)
    return len(out)


# render/pipeline.cpp: ListHeader (magic "RNPL", version 3 or 4, key size, streams), then records (u32 size, the key
# ...). PipelineKey: two shader hashes (u64), layout hash, topology, 4 colour formats, depth format, colour count,
# samples, 4 blend controls, 9 more u32 fields (offset 108 on), bool_mask[8], bool_values[8], blend_skip, output_trim;
# version 4 (2026-10-18) adds alpha_func at 180 (constant 903 + 1, banjo_deko3d_alpha_spec; version 3 had padding there)
# and a reserved word.
# version 5 (banjo-nx 2026-10-31, here 2026-11-03: banjo_gpu_fetch_spec) adds fetch_types[4] at 192 (constants 920-923, each
# + 1) and tess_kind at 208 (constant 904 + 1 for a tessellated draw), and a padding word.
# sasrt-nx (2026-11-09, the fifth GPU round): the offsets as render/pipeline.h's PipelineKey has them: reserved at 184,
# fetch_types[4] at 188, tess_kind at 204, fetch_pad (constant 926) at 208, sasrt_words at 212 (this tool read them all 4
# bytes on, from 192: every specialised variant it made since the GPU rounds had 926, 932-944 from the next word, and
# the console compiled the ones it drew; checked against the console's list 1109b: 208 holds the plain-fetch masks).
# Version 7: sasrt_words[20] (constants 950-957 from [12]-[15], 958-973 from [16]-[19]).
# ssasr-nx (2026-11-30): version 8, sasrt_words[34]: [20]-[27] fetch constants 8-15's conversion words and 3D / cube
# exponents (constants 1300 + r, 1316 + r, 1332 + r; ssasr_gpu_fetch_conversion_hi), [28]-[33] the scale codes of fetch
# constants 0-15 (1350-1355; ssasr_gpu_fetch_scale_spec); [34] the pixel shader's constant 1360 (bit 0: pass sizert's
# off half), [35] 0; then bound_fetch_words[16] (the vertex shader's 1361 + k: pass vfetch) and fetch_types_hi[12] (its
# 1384-1395, the types + 1 of bound fetches 4-15).
# Port 461 (2026-12-01, the ultimate base): version 9 is that layout (472 bytes), and fetch_types_hi[0]-[4] (fetches 4-8)
# are port 419's constants 980-984, [5]-[11] (fetches 9-15) 1389-1395. A version 8 list is either port 419's (320 bytes:
# fetch_types_hi[5] at 296 and a pad, after twenty sasrt_words) or ssasr-nx's own (472 bytes, version 9's layout).
LIST_KEY_SIZES = {3: 184, 4: 192, 5: 216, 6: 264, 7: 296, 9: 472}
LIST_V8_SIZES = (320, 472)  # port 419's, ssasr-nx's
OFF_V8_FETCH_TYPES_HI = 296  # port 419's version 8
OFF_SASRT_WORDS = 212
OFF_BOUND_WORDS = OFF_SASRT_WORDS + 36 * 4
OFF_TYPES_HI = OFF_BOUND_WORDS + 16 * 4
LIST_KEY_SIZE = 184
OFF_BOOL_MASK, OFF_BOOL_VALUES, OFF_BLEND_SKIP, OFF_OUTPUT_TRIM, OFF_ALPHA_FUNC = 108, 140, 172, 176, 180
OFF_FETCH_TYPES, OFF_TESS_KIND, OFF_FETCH_PAD = 188, 204, 208
OFF_PER_INSTANCE, OFF_RECT_LIST, OFF_POINT_SPRITE = 96, 100, 104
OFF_DEPTH_CONTROL = 76  # banjo-nx (2026-10-19): RB_DEPTHCONTROL (constant 909, banjo_deko3d_early_z)
OFF_STENCIL_REF_MASK = 80  # 2026-10-20: ref, read mask, write mask (bits 16-23)
# Pseudo constants in a pipeline's spec (never a shader's id): a tessellated draw's, one with a geometry shader, and
# (2026-10-19) whether the draw writes depth or stencil (depth_writes below).
FLAG_TESS, FLAG_GS, FLAG_DEPTH_WRITES = -1, -2, -3


def depth_writes(dc, stencil_ref_mask=None):
    """render/pipeline.cpp's rule for constant 909 (2026-10-20): the draw writes depth (bit 2), or its stencil test
    can write (bit 0, a write mask, an op of either face not KEEP: bits 11-19, and 23-31 with bit 7). Without the
    mask (a variants-log line) a test with any op not KEEP counts as writing."""
    if dc & 4:
        return 1
    if not dc & 1:
        return 0
    ops = ((dc >> 11) & 0x1FF) != 0 or (dc & 0x80 and ((dc >> 23) & 0x1FF) != 0)
    if stencil_ref_mask is not None and not (stencil_ref_mask >> 16) & 0xFF:
        return 0
    return 1 if ops else 0

# 2026-11-01 (rc10's black screen): an interpolation qualifier may come first ("centroid in", XenosRecomp), as
# plume_deko3d's own parse takes it.
LOC_IN_RE = re.compile(r'^layout\(location = (\d+)\) (?:(?:centroid|sample|noperspective|flat) )?in ', re.M)
LOC_OUT_RE = re.compile(r'^layout\(location = (\d+)\) (?:(?:centroid|sample|noperspective|flat) )?out ', re.M)


_MASKS = {}


def location_mask(text, regex):
    # Memoised by the text's identity (the callers keep each shader's text): a list has tens of thousands of pipelines
    # over a few thousand shaders, and the regex over a vertex shader's whole text per pipeline took most of the time.
    key = (id(text), regex.pattern)
    hit = _MASKS.get(key)
    if hit is not None and hit[0] is text:
        return hit[1]
    mask = 0
    for m in regex.finditer(text):
        if int(m.group(1)) < 32:
            mask |= 1 << int(m.group(1))
    _MASKS[key] = (text, mask)
    return mask


_VSZERO = {}


def vs_zero_mask(text):
    hit = _VSZERO.get(id(text))
    if hit is not None and hit[0] is text:
        return hit[1]
    m = re.search(r'^// banjo-vszero=0x([0-9a-f]+)$', text, re.M)
    v = int(m.group(1), 16) if m else 0
    _VSZERO[id(text)] = (text, v)
    return v


def stage_spec(prefix, spec, vs_text, ps_text, ps_present=True):
    """The constants one stage of a list pipeline gets, as render/pipeline.cpp and plume_deko3d give them (2026-10-18,
    docs/deko3d-shader-optimisations.md): 904 = 1 unless the pipeline is a tessellated draw's (banjo_deko3d_tess_spec);
    the vertex shader's 905, the locations its pixel shader reads of the ones it writes, when that is not all of them
    (none without a pixel shader; left out with a geometry shader, which reads them all)."""
    out = {k: v for k, v in spec.items() if k >= 0}
    if not spec.get(FLAG_TESS, 0):
        out[904] = 1
    if (prefix == 'vs' and not spec.get(FLAG_GS, 0) and vs_text is not None and
            'SPIRV_CROSS_CONSTANT_ID_905' in vs_text and (ps_text is not None or not ps_present)):
        outs = location_mask(vs_text, LOC_OUT_RE)
        mask = (location_mask(ps_text, LOC_IN_RE) if ps_text is not None else 0) & outs
        if mask != outs:
            out[905] = mask
    # the pixel shader's 909 (2026-10-19, banjo_deko3d_early_z): depth tested first where the draw writes neither
    # depth nor stencil (a variants-log line has no flag: the renderer logs 909 itself)
    if (prefix == 'ps' and ps_text is not None and 'SPIRV_CROSS_CONSTANT_ID_909' in ps_text and
            FLAG_DEPTH_WRITES in spec and not spec[FLAG_DEPTH_WRITES]):
        out[909] = 1
    # the pixel shader's 906: its inputs the vertex shader writes as zero (deko3d_glsl_opt.py vszero / pszero)
    if (prefix == 'ps' and not spec.get(FLAG_GS, 0) and vs_text is not None and ps_text is not None and
            'SPIRV_CROSS_CONSTANT_ID_906' in ps_text):
        zero = vs_zero_mask(vs_text) & location_mask(ps_text, LOC_IN_RE)
        if zero:
            out[906] = zero
    # vivapinata-nx (2026-11-03, deko3d_glsl_opt.py vskill): both stages' 914, when the vertex shader kills vertices and the
    # pipeline has a pixel shader and no geometry shader.
    if (vs_text is not None and ps_text is not None and not spec.get(FLAG_GS, 0) and
            'SPIRV_CROSS_CONSTANT_ID_914' in vs_text):
        out[914] = 1
    return out


def generic_drops(cid):
    """port 253 (rr6-nx, 2026-11-22): the constants plume_deko3d's genericDrops leaves out of a stage's generic
    variant (the bools, 900, 901, 903-906, 909, 920-923, 929): keep the two lists the same."""
    return 1000 <= cid <= 1255 or cid in (900, 901, 903, 904, 905, 906, 909, 929) or 920 <= cid <= 923


# Port 986 (spacemarine-nx's pull request 4, BanhMi93P; reworked): plume's wider generic variant (genericDropsWideOnly,
# renut_deko3d_generic_drops_wide): these constants dropped too. Keep the two lists the same. With --generic each
# pipeline's wide generic variant is made beside its classic one (nothing made before is left out), so a cache holds the
# generic variant the runtime asks for first. RENUT_GENERIC_DROPS_WIDE=0: the classic ones only, as before.
GENERIC_WIDE = os.environ.get('RENUT_GENERIC_DROPS_WIDE', '1') != '0'


def generic_drops_wide(cid):
    return generic_drops(cid) or cid == 926 or 932 <= cid <= 944 or cid == 946 or 950 <= cid <= 973 or 1300 <= cid <= 1355 or cid == 1403


# 2026-10-18: alpha functions (constant 903 = function + 1) assumed for a list pipeline that records none (a version 3
# list, or a record converted from one): 8 (no alpha test) and 7 (>=, the alpha-to-coverage test at 0.5), the two the
# Ryujinx runs saw 161 of 164 times, and 5 (>, 103 of the 183 variants run 47 compiled during play); the console builds
# the specialised pipelines from them without compiling.
ALPHA_GUESS = (8, 7, 5)


# sasrt-nx (2026-11-08, the third GPU round): the pixel shaders sasrt_gpu_gpr_cap(_filter) compile with constant 910 = 1
GPR_CAP_PS = {'364C9BF8579CE602', 'F646B7A8A3A7218B', '92D1F7E40EBB8E86', '9041AFF62011FC58'}


def round_vs_specs(prefix, specs):
    """banjo-nx (2026-11-20, --round-guess): a vertex shader's variant from a list record made before the GPU rounds as
    the draws key it now: the memory fetches' byte-order words 937 / 939 (render/draw.cpp SasrtSpecWordsOf) at the two
    values N&B's console and Ryujinx runs asked for (0x200000 / 0x800 for its vertex buffers, 0x80000000 for both), and
    the vertex epilogue word 932 at 7 beside --sasrt-guess's 5. A shader that declares none of them keeps one variant."""
    for s in specs:
        yield s
        if ROUND_GUESS and prefix == 'vs' and 937 not in s:
            for b937, b939 in ((0x200000, 0x800), (0x80000000, 0x80000000)):
                g = {**s, 937: b937, 939: b939}
                yield g
                if g.get(932) == 5:
                    yield {**g, 932: 7}


def sasrt_guess(hashes, spec):
    """sasrt-nx (2026-11-08, --sasrt-guess): a listed pipeline (from a list made before the third round's key words) as a
    race draw keys it now: the vertex epilogue's word 5 (constant 932: no screen-space draw, no depth remap, both items
    on) and the register cap of the listed pixel shaders (910 = 1). The draws' own words for their 3D fetches, memory
    fetches and exports are not guessed (their values are the draw's)."""
    g = dict(spec)
    if hashes[0] != '0' * 16 and 932 not in g:
        g[932] = 5
    if hashes[1] in GPR_CAP_PS:
        g[910] = 1
    # sasrt-nx (2026-11-08, the fourth round): the export window from the constant buffer (944; only the memexport vertex
    # shaders declare it, the others get no define)
    if hashes[0] != '0' * 16 and 944 not in g:
        g[944] = 1
    return g


# dmc_devil-nx (517b4928, DMC-11: "Both spec and generic tail carry 924/925/927"): the generic pipeline a specialised key
# draws with until its own is built (render/pipeline.cpp GetPipelineSlow) is the key with its bools, alpha function, fetch
# types, tess kind, fetch pad and spec words cleared, but its reserved word kept and, with asura_renut_generic_keeps_clamps
# (off by default since port 390), sasrt_words[7] bits 28-31 and 16 (and 24-27 with dmc_renut_target_wide_alpha). Build
# so gives it 924, 925 / 927,
# 929 and 990 as the specialised key's, which the tail below has none of: the console compiled those generic variants as
# it went. Each such generic is made too, beside the base's tail (nothing the tool made before is left out), and 927 has
# Build's value (2 for asura-nx's fixed16 bit 16; 1 before). DMC_VARIANT_GENERIC_TARGETS=0: as before;
# DMC_VARIANT_GENERIC_CLAMPS=1: for a game that turns asura_renut_generic_keeps_clamps on (port 390: off by default, so
# the clamped generics are left out unless asked for; they were made by default before).
GENERIC_TARGETS = os.environ.get('DMC_VARIANT_GENERIC_TARGETS', '1') != '0'
# Port 2005 (the tool's half: scconv-nx, 2026-12-22, whose first console run compiled 282 variants made here with another 927; the rule:
# render/spec_word7_rule.h): bits 11-26 of sasrt_words[7] are constant 1402's (the 3D textures of certain size), so bit 16 and bits 24-27 mean
# asura's and dmc's targets only in a game that has those keys on. Set the package's own switches for such a game here too:
# ASURA_GLSL_FIXED16_BIAS=1, DMC_TARGET_WIDE_ALPHA=1 (or DMC_VARIANT_WIDE_ALPHA=1).
FIXED16 = os.environ.get('ASURA_GLSL_FIXED16_BIAS', '0') == '1'
WIDE_ALPHA = '1' in (os.environ.get('DMC_VARIANT_WIDE_ALPHA', '0'), os.environ.get('DMC_TARGET_WIDE_ALPHA', '0'))


def word7_marks(fixed16, wide_alpha):
    """The bits of sasrt_words[7] that are such marks with these keys."""
    return (0x10000 if fixed16 else 0) | (0x0F000000 if wide_alpha else 0)


GENERIC_KEPT7 = 0xF0000000 | word7_marks(FIXED16, WIDE_ALPHA) if os.environ.get('DMC_VARIANT_GENERIC_CLAMPS', '0') == '1' else 0


def known_3d(sw7, fixed16=None, wide_alpha=None):
    """Constant 1402: the fetch constants whose 3D texture has a certain size, but those whose bits a mark may have."""
    marks = word7_marks(FIXED16 if fixed16 is None else fixed16, WIDE_ALPHA if wide_alpha is None else wide_alpha)
    return (sw7 & ~marks) >> 11 & 0xFFFF


def target_bias_927(sw7, fixed16=None, wide_alpha=None):
    """render/pipeline.cpp Build's constant 927 beside 925 (blur_renut_target_bias_rgb, on): 2 with asura-nx's fixed16
    bit (sasrt_words[7] bit 16), 1 | the wide-alpha targets << 4 (bits 24-27, dmc_renut_target_wide_alpha), else 1."""
    if (FIXED16 if fixed16 is None else fixed16) and sw7 & 0x10000:
        return 2
    if (WIDE_ALPHA if wide_alpha is None else wide_alpha) and sw7 & 0x0F000000:
        return 1 | (((sw7 >> 24) & 0xF) << 4)
    return 1


def generic_of(tail, ps, reserved, no_clip, sw7, kept7=None):
    """The generic pipeline's constants (GetPipelineSlow), from the tail (900, 901 and the flags) and what it keeps."""
    kept = sw7 & (GENERIC_KEPT7 if kept7 is None else kept7)
    g = dict(tail)
    if ps and (reserved >> 4) & 0xF:
        g[924] = (reserved >> 4) & 0xF
    if ps and reserved >> 8:
        g[925] = reserved >> 8
        g[927] = target_bias_927(kept)
    if ps and kept >> 28:
        g[990] = kept >> 28
    if no_clip:
        g[929] = 0
    return g


# pgr3-nx (2026-12-15, pgr3_gpu_raw_vertex_inputs): the raw vertex inputs' constants (1430 + location, 1470 + n) come from the vertex layout,
# not from the pipeline's key: render/pipeline.cpp AddRawVertexInputs, here from a list record's layout. A list recorded by a build from before
# the packed vertex elements has other layouts, so only the lists named with --raw-inputs are asked, and what they say of a vertex shader goes to
# every pipeline that has it (a shader is drawn with one or two layouts).
RAW_FORMATS = {'R32_FLOAT': (1, 1), 'R32G32_FLOAT': (2, 2), 'R32G32B32_FLOAT': (3, 3), 'R32G32B32A32_FLOAT': (4, 4), 'R16G16_FLOAT': (5, 1),
               'R16G16_UNORM': (6, 1), 'R16G16_SNORM': (7, 1), 'R16G16_SSCALED': (8, 1), 'R16G16_USCALED': (9, 1), 'R16G16B16A16_FLOAT': (10, 2),
               'R16G16B16A16_UNORM': (11, 2), 'R16G16B16A16_SNORM': (12, 2), 'R16G16B16A16_SSCALED': (13, 2), 'R16G16B16A16_USCALED': (14, 2),
               'R8G8B8A8_UNORM': (15, 1), 'R8G8B8A8_SNORM': (16, 1), 'R8G8B8A8_SSCALED': (17, 1), 'R8G8B8A8_USCALED': (18, 1), 'B8G8R8A8_UNORM': (19, 1),
               'R10G10B10A2_UNORM_VERTEX': (20, 1), 'R10G10B10A2_SNORM_VERTEX': (21, 1)}
RAW_STREAMS = 16


def render_formats():
    """plume's RenderFormat: number -> name"""
    text = open(os.path.join(ROOT, 'app', 'thirdparty', 'plume', 'plume_render_interface_types.h'), encoding='utf-8').read()
    body = re.search(r'enum class RenderFormat \{(.*?)\};', text, re.S).group(1)
    body = re.sub(r'//[^\n]*', '', body)
    return dict(enumerate(n.strip() for n in body.split(',') if n.strip()))


def raw_constants(locations, strides, elements, names):
    """AddRawVertexInputs: {constant: value}, empty where the elements stay as they are. elements: (location, format, slot, offset)"""
    found, parts = [], [0] * RAW_STREAMS
    for location, fmt, slot, offset in elements:
        if slot >= RAW_STREAMS or location >= 32 or len(found) >= 32 or location not in locations:
            continue
        number, words = RAW_FORMATS.get(names.get(fmt), (0, 0))
        word = offset // 4
        if not number or offset & 3 or (word + words) * 4 > strides[slot] or word + words > 32:
            return {}
        for w in range(word, word + words):
            parts[slot] |= 1 << (w // 4)
        found.append((location, number, slot, word))
    raw, first = 0, []
    for p in parts:
        first.append(raw)
        raw += bin(p).count('1')
    if raw >= len(found) or raw > 8 or len(locations) + raw > 32:
        return {}
    out = {}
    for location, number, slot, word in found:
        attribute = first[slot] + bin(parts[slot] & ((1 << (word // 4)) - 1)).count('1')
        out[1430 + location] = 0x80000000 | number | (attribute * 4 + (word & 3)) << 8
    n = 0
    for slot, p in enumerate(parts):
        for part in range(32):
            if p >> part & 1:
                out[1470 + n] = 0x80000000 | min(4, strides[slot] // 4 - part * 4) << 16 | slot << 8 | part
                n += 1
    return out


def read_raw_inputs(path, glsl_dir):
    """{vertex shader: [its raw constants, one dict a layout]} from a list's records"""
    data = open(path, 'rb').read()
    magic, _, key_size, _ = struct.unpack_from('<4sIII', data, 0)
    if magic != b'RNPL':
        sys.exit(f'deko3d_variant_cache: {path}: not a pipeline list')
    names, out, locations, at = render_formats(), {}, {}, 16
    while at + 4 <= len(data):
        (size,) = struct.unpack_from('<I', data, at)
        at += 4
        end = at + size
        if end > len(data) or size < key_size + RAW_STREAMS * 5 + 4:
            break
        vs = f"{struct.unpack_from('<Q', data, at)[0]:016X}"
        p = at + key_size
        strides = []
        for _ in range(RAW_STREAMS):
            strides.append(struct.unpack_from('<I', data, p + 1)[0] if data[p] else 0)
            p += 5
        (count,) = struct.unpack_from('<I', data, p)
        p += 4
        elements = []
        for _ in range(count):
            p += 1 + data[p] + 4  # (the name and its index)
            location, fmt, slot, offset = struct.unpack_from('<4I', data, p)
            p += 16
            elements.append((location, fmt, slot, offset))
        at = end
        if vs not in locations:
            f = os.path.join(glsl_dir, f'vs_{vs}.glsl')
            text = open(f, encoding='utf-8').read() if os.path.exists(f) else ''
            locations[vs] = {int(n) for n in re.findall(r'const uint g_rv(\d+) = ', text)}
        if locations[vs]:
            raw = raw_constants(locations[vs], strides, elements, names)
            if raw not in out.setdefault(vs, []):
                out[vs].append(raw)
    return out


def read_list(path, blend_skip_on, alpha_guess=ALPHA_GUESS, primary_only=False):
    """blend_skip_on: keep the keys' blend skip (constant 900); off (Renut's renderer since package 30,
    banjo_renut_blend_skip) the pipelines are built without it, whatever the list recorded. alpha_guess: the
    alpha functions (903 values) also made for a pipeline with a pixel shader whose record has none. primary_only
    (ssasr-nx, 2026-12-02, tools/deko3d_variant_predict.py): each record's own pipeline only (what the configuration
    that wrote the list asked for), none of the A/B halves or guesses added after it."""
    data = open(path, 'rb').read()
    magic, version, key_size, streams = struct.unpack_from('<4sIII', data, 0)
    if magic != b'RNPL' or not (LIST_KEY_SIZES.get(version) == key_size or (version == 8 and key_size in LIST_V8_SIZES)):
        sys.exit(f'deko3d_variant_cache: {path}: not a version 3, 4 or 5 pipeline list ({magic}, {version}, {key_size})')
    full = key_size >= 472  # port 461: ssasr-nx's words (version 9, or ssasr-nx's own version 8)
    at = 16
    out = []
    while at + 4 <= len(data):
        (size,) = struct.unpack_from('<I', data, at)
        at += 4
        if at + size > len(data) or size < key_size:
            break
        vs, ps = struct.unpack_from('<QQ', data, at)
        mask = struct.unpack_from('<8I', data, at + OFF_BOOL_MASK)
        values = struct.unpack_from('<8I', data, at + OFF_BOOL_VALUES)
        blend_skip, output_trim = struct.unpack_from('<II', data, at + OFF_BLEND_SKIP)
        alpha_func = struct.unpack_from('<I', data, at + OFF_ALPHA_FUNC)[0] if version >= 4 else 0
        fetch_types = struct.unpack_from('<4I', data, at + OFF_FETCH_TYPES) if version >= 5 else (0, 0, 0, 0)
        tess_kind = struct.unpack_from('<I', data, at + OFF_TESS_KIND)[0] if version >= 5 else 0
        sw = struct.unpack_from('<36I', data, at + OFF_SASRT_WORDS) if full else (
            struct.unpack_from('<20I', data, at + OFF_SASRT_WORDS) + (0,) * 16 if version >= 7 else (
                struct.unpack_from('<12I', data, at + OFF_SASRT_WORDS) + (0,) * 24 if version >= 6 else (0,) * 36))
        # ssasr-nx (2026-11-30, the shader census): the vertex shader's bound fetches (pass vfetch)
        bound = struct.unpack_from('<16I', data, at + OFF_BOUND_WORDS) if full else (0,) * 16
        types_hi = struct.unpack_from('<12I', data, at + OFF_TYPES_HI) if full else (
            struct.unpack_from('<5I', data, at + OFF_V8_FETCH_TYPES_HI) + (0,) * 7 if version == 8 else (0,) * 12)
        # sasrt-nx (2026-11-08, sasrt_gpu_plain_fetches): the key's word after tess_kind (fetch_pad), constant 926
        plain = struct.unpack_from('<I', data, at + OFF_FETCH_PAD)[0] if version >= 5 else 0
        # sasrt-nx (2026-11-08, sasrt_gpu_clip_spec): the key's reserved word (after alpha_func), bit 3 clear: the draw
        # had no user clip plane, constant 929 = 0 (every list made before the key: no SASRT draw has a plane)
        reserved = struct.unpack_from('<I', data, at + OFF_ALPHA_FUNC + 4)[0] if version >= 4 else 0
        no_clip = vs != 0 and not (reserved & 8)
        per_instance, rect_list, point_sprite = struct.unpack_from('<III', data, at + OFF_PER_INSTANCE)
        depth_control, stencil_ref_mask = struct.unpack_from('<II', data, at + OFF_DEPTH_CONTROL)
        fetch_types = struct.unpack_from('<4I', data, at + OFF_FETCH_TYPES) if version >= 5 else (0, 0, 0, 0)
        tess_kind = struct.unpack_from('<I', data, at + OFF_TESS_KIND)[0] if version >= 5 else 0
        at += size
        tail = {FLAG_TESS: per_instance, FLAG_GS: rect_list | point_sprite,
                FLAG_DEPTH_WRITES: depth_writes(depth_control, stencil_ref_mask)}
        if blend_skip and blend_skip_on:
            tail[900] = blend_skip
        if output_trim:
            tail[901] = output_trim
        spec = dict(tail)
        if alpha_func:
            spec[903] = alpha_func
        if tess_kind:
            spec[904] = tess_kind
        for k in range(4):
            if fetch_types[k]:
                spec[920 + k] = fetch_types[k]
        # port 419 (sleeping-dogs-nx's 9 slots): fetches 4-8, constants 980-984 (port 461: types_hi[0]-[4])
        for k in range(5):
            if types_hi[k]:
                spec[980 + k] = types_hi[k]
        # sasrt-nx (2026-11-08, the third GPU round; render/draw.cpp SasrtSpecWordsOf): the vertex epilogue (932), the
        # memory fetches' byte order (937-939), the pixel shader's 3D fetches (934-936)
        if sw[0] and vs:
            spec[932] = sw[0]
        if sw[4] and vs:
            spec[937], spec[938], spec[939] = sw[4], sw[5], sw[6]
        for k in range(1, 4):
            if sw[k] and ps:
                spec[933 + k] = sw[k]
        if sw[7] & 3 and ps:  # sasrt-nx (2026-11-08): sasrt_gpu_gpr_cap(_filter), constant 910
            spec[910] = 1
        if sw[7] & 0x100 and ps:  # vivapinata-nx (2026-11-12): vivapinata_shader_round's off half, constant 975
            spec[975] = 0
        if sw[7] & 0x200 and ps:  # vivapinata-nx (2026-11-12): vivapinata_shader_noearly, constant 976
            spec[976] = 0
        if sw[7] & 0x400 and ps:  # vivapinata-nx (2026-11-12): vivapinata_shader_earlykill, constant 977
            spec[977] = 1
        if sw[7] & 4 and vs:  # sasrt-nx (2026-11-08): sasrt_gpu_export_window_ubo, constant 944
            spec[944] = 1
        if sw[7] >> 28 and ps:  # dishonored-nx (2026-10-31; port 106): dishonored_renut_clamp_7e3, constant 990
            spec[990] = sw[7] >> 28
        if sw[8] and vs:  # sasrt-nx (2026-11-08): sasrt_gpu_export_format_spec, constants 940-943
            for k in range(4):
                spec[940 + k] = sw[8 + k]
            # Port 1144 (render/export_words.h): bits 24-26 of [9]: which 32 registers 940 names (constant 946; 0: not set)
            spec[941] = sw[9] & 0xFFFFFF
            if sw[9] >> 24 & 7:
                spec[946] = sw[9] >> 24 & 7
        if plain and ps:
            spec[926] = plain
        if ps:  # sasrt-nx (2026-11-09, sasrt_gpu_fetch_conversion_spec): constants 950-957
            for r in range(8):
                field = (sw[12 + r // 2] >> (16 * (r & 1))) & 0xFFFF
                if field & 0x8000:
                    spec[950 + r] = field
                e3 = (sw[16 + r // 4] >> (8 * (r & 3))) & 0xFF
                ec = (sw[18 + r // 4] >> (8 * (r & 3))) & 0xFF
                if e3 & 0x80:
                    spec[958 + r] = e3
                if ec & 0x80:
                    spec[966 + r] = ec
            # ssasr-nx (2026-11-30, ssasr_gpu_fetch_conversion_hi): fetch constants 8-15 likewise
            for r in range(8, 16):
                k = r - 8
                field = (sw[20 + k // 2] >> (16 * (k & 1))) & 0xFFFF
                if field & 0x8000:
                    spec[1300 + r] = field
                e3 = (sw[24 + k // 4] >> (8 * (k & 3))) & 0xFF
                ec = (sw[26 + k // 4] >> (8 * (k & 3))) & 0xFF
                if e3 & 0x80:
                    spec[1316 + r] = e3
                if ec & 0x80:
                    spec[1332 + r] = ec
            # ssasr-nx (2026-11-30, ssasr_gpu_fetch_scale_spec): the scale codes
            for i in range(6):
                if sw[28 + i]:
                    spec[1350 + i] = sw[28 + i]
            if sw[34] & 0x30 == 0x10:  # port 1253 (render/early_z_rule.h): inside an occlusion query, no 909
                spec[FLAG_DEPTH_WRITES] = 1
            if sw[34] & 1:  # ssasr-nx (2026-11-30): ssasr_gpu_size_roundtrip's off half, constant 1360
                spec[1360] = 1
            if sw[34] & 4:  # ssasr-nx (2026-11-30): ssasr_gpu_pixel_origin_spec, constant 1378
                spec[1378] = 1
            # ssasr-nx (2026-12-01, the Sunshine Tour shader work; render/pipeline.cpp): the stacked layer counts (1400),
            # the texel steps' certain sizes (1401 2D, 1402 3D) and the switches 1404-1406
            if sw[34] >> 8:
                spec[1400] = sw[34] >> 8
            if sw[35] >> 16:
                spec[1401] = sw[35] >> 16
            if known_3d(sw[7]):  # (port 2005)
                spec[1402] = known_3d(sw[7])
            for b in range(6):  # 1404-1406, 1407 (sun verify), 1408 (preshader second set), 1409 (clamp census)
                if sw[35] & (4 << b):
                    spec[1404 + b] = 1
        if sw[35] & 2:  # ssasr-nx (2026-12-01, ssasr_gpu_flt_max_neg): constant 1403, both stages
            spec[1403] = 1
        if vs and sw[35] & 1:  # ssasr-nx (2026-11-30, ssasr_gpu_base_index_spec): constant 1377
            spec[1377] = 1
        if vs:  # ssasr-nx (2026-11-30, the shader census): bound fetch k's word (1361 + k), types 4-15 (1380 + k)
            for k in range(16):
                if bound[k]:
                    spec[1361 + k] = bound[k]
            for k in range(5, 12):  # port 461: fetches 9-15 (4-8 are 980-984 above)
                if types_hi[k]:
                    spec[1384 + k] = types_hi[k]
        if no_clip:
            spec[929] = 0
        # blur-nx (2026-11-17): halo3-nx's target constants, as render/pipeline.cpp gives them: the gamma targets (924, the
        # key's reserved bits 4-7) and the colour exponent biases (925, bits 8-31), with blur_renut_target_bias_rgb's 927 (on
        # by default) beside 925. Not here before: those pipelines' variants were compiled on the device every time.
        if ps and (reserved >> 4) & 0xF:
            spec[924] = (reserved >> 4) & 0xF
        if ps and reserved >> 8:
            spec[925] = reserved >> 8
            spec[927] = target_bias_927(sw[7]) if GENERIC_TARGETS else 1  # dmc_devil-nx: Build()'s value
        for w in range(8):
            for b in range(32):
                if mask[w] >> b & 1:
                    spec[1000 + w * 32 + b] = values[w] >> b & 1
        hashes = (f'{vs:016X}', f'{ps:016X}')
        if not full:
            # ssasr-nx (2026-11-30, the shader census): a list made before version 8 has no pixel origin or base index
            # words; most draws have both 0 (constants 1378 and 1377, A/B 313 and 314), so its pipelines are made with
            # them (the read-at-run-time variant is what a draw with another origin, or the A/B's off half, compiles)
            if ps:
                spec[1378] = 1
            if vs:
                spec[1377] = 1
        out.append((hashes, spec))
        if primary_only:
            continue
        if no_clip:
            # sasrt-nx (2026-11-08): the same pipeline with sasrt_gpu_clip_spec off (its A/B's off half, the round-off
            # configs): the vertex shader keeps its clip distance
            out.append((hashes, {k: v for k, v in spec.items() if k != 929}))
        if ps and any(950 <= k <= 973 for k in spec):
            # sasrt-nx (2026-11-09, the fifth round): the same pipeline with sasrt_gpu_fetch_conversion_spec and
            # sasrt_gpu_fetch_exp_3d_spec off (their A/B's off halves), and with each alone on
            out.append((hashes, {k: v for k, v in spec.items() if not 950 <= k <= 973}))
            out.append((hashes, {k: v for k, v in spec.items() if not 958 <= k <= 973}))
            out.append((hashes, {k: v for k, v in spec.items() if not 950 <= k <= 957}))
        # ssasr-nx (2026-11-30): ssasr_gpu_fetch_conversion_hi's off half (A/B 306) and ssasr_gpu_fetch_scale_spec's
        # (A/B 307), each alone, as the fifth round's halves above
        if not NO_HALVES and ps and any(1308 <= k <= 1347 for k in spec):  # port 461: with --census-halves
            out.append((hashes, {k: v for k, v in spec.items() if not 1308 <= k <= 1347}))
        if not NO_HALVES and ps and any(1350 <= k <= 1355 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not 1350 <= k <= 1355}))
        # ssasr-nx (2026-11-30, the shader census): the off halves of A/B 308-315, each alone: a bound fetch word without
        # its index (bit 5), layout (bit 6), byte order (bit 7, and bit 27 with it) or folded selects (bit 27), the types
        # 4-15 read at run time, the pixel shader with 1360 = 1 (the size round trip kept) or without 1378 (the pixel
        # origin read), and the vertex shader without 1377
        def without(s, lo, hi, mask):  # noqa: E306
            half = {k: (v & ~mask if lo <= k <= hi else v) for k, v in s.items()}
            return {k: v for k, v in half.items() if not (lo <= k <= hi and not v)}
        if not NO_HALVES and vs and any(1361 <= k <= 1376 for k in spec):
            for bits in (32, 64, 128 | (1 << 27), 1 << 27):
                out.append((hashes, without(spec, 1361, 1376, bits)))
        if not NO_HALVES and vs and any(1389 <= k <= 1395 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not 1389 <= k <= 1395}))
        if not NO_HALVES and vs and any(980 <= k <= 984 for k in spec):  # port 461: 4-8 too, where port 419 leaves them
            out.append((hashes, {k: v for k, v in spec.items() if not (980 <= k <= 984 or 1389 <= k <= 1395)}))
        if not NO_HALVES and ps and spec.get(926, 0) and not spec.get(1360, 0):
            out.append((hashes, {**spec, 1360: 1}))
        if not NO_HALVES and ps and spec.get(1378, 0):
            out.append((hashes, {k: v for k, v in spec.items() if k != 1378}))
        if not NO_HALVES and vs and spec.get(1377, 0):
            out.append((hashes, {k: v for k, v in spec.items() if k != 1377}))
        # A/B 316: the whole batch off at once (none of its words; the pixel shader's 1360 = 1)
        batch = lambda k: 1308 <= k <= 1347 or 1350 <= k <= 1355 or 1361 <= k <= 1395 or k in (1377, 1378)  # noqa: E731
        if (not NO_HALVES or BATCH_OFF) and any(batch(k) for k in spec):
            off = {k: v for k, v in spec.items() if not batch(k)}
            if ps and spec.get(926, 0):
                off[1360] = 1
            out.append((hashes, off))
        if (any(mask) or alpha_func or tess_kind or any(fetch_types) or plain or no_clip or any(sw) or any(bound) or
                any(types_hi)):
            out.append((hashes, tail))  # the generic pipeline a specialised key draws with until it is built
        # dmc_devil-nx (GENERIC_TARGETS): that generic as Build makes it, for a key render/pipeline.cpp Specialised
        # calls specialised (the kept word-7 bits are not a specialisation), when it differs from the tail
        if GENERIC_TARGETS and (any(mask) or alpha_func or tess_kind or any(fetch_types) or plain or
                                any((w & ~GENERIC_KEPT7) if k == 7 else w for k, w in enumerate(sw))):
            generic = generic_of(tail, ps, reserved, no_clip, sw[7])
            if generic != tail:
                out.append((hashes, generic))
        made = [spec]
        if not alpha_func and ps:
            for guess in alpha_guess:
                guessed = dict(spec)
                guessed[903] = guess
                out.append((hashes, guessed))
                made.append(guessed)
        # port 44 (rr6-nx, 2026-11-08): a list made before the plain-fetch key records 0 there. A draw whose fetch
        # constants have no signs, gamma or exponent adjust gets 926 = its pixel shader's textureFetchMask without bit 31
        # (render/draw.cpp PlainFetchMask), so that variant is made too for each (--plain-guess, from the shader table).
        guess_mask = PLAIN_GUESS.get(ps) if ps and not plain else None
        # vivapinata-nx (2026-11-12, the shader round): with vivapinata_shader_round, 926 also has the vertex shader's
        # fetch constants (render/draw.cpp SasrtPlainFetchMask's vs_entry), which no list before it recorded: those
        # variants too, the vertex shader's fetches guessed plain as the pixel shader's are.
        vs_mask = PLAIN_GUESS.get(vs, 0) if ps else 0
        if guess_mask:
            for s in made:
                out.append((hashes, {**s, 926: guess_mask}))
                if vs_mask:
                    out.append((hashes, {**s, 926: guess_mask | vs_mask}))
        if plain and vs_mask and (plain | vs_mask) != plain:
            for s in made:
                out.append((hashes, {**s, 926: plain | vs_mask}))
        # banjo-nx (2026-11-20, --round-guess; the console's misses): a list record made before the GPU rounds has none
        # of their run-time words, and the draws ask for them: the fetch conversion words (950 + r) and the 3D exponent
        # words (958 + r, 966 + r) of each pixel-shader fetch r < 8 (render/draw.cpp SasrtSpecWordsOf), and bit 31 of
        # 926 (sasrt_gpu_one_x: 1x targets, scale code 0). For a plain fetch (its bit in 926) those words are exactly
        # 0x8000 and 0x80 (no gamma, signs or exponent: what makes it plain), so for each 926 guess the variant with
        # them, and the same with bit 31. The shader's own declarations drop the words it does not have.
        if ROUND_GUESS and ps and not any(950 <= k <= 973 for k in spec):
            masks = {m for m in (guess_mask, guess_mask | vs_mask if guess_mask else 0, plain,
                                 plain | vs_mask if plain else 0) if m}
            for m in masks:
                words = {}
                for r in range(8):
                    if m >> r & 1:
                        words[950 + r] = 0x8000
                        words[958 + r] = 0x80
                        words[966 + r] = 0x80
                for s in made:
                    out.append((hashes, {**s, **words, 926: m & 0x7FFFFFFF}))
                    out.append((hashes, {**s, **words, 926: (m & 0x7FFFFFFF) | 0x80000000}))
    return out


# port 44: pixel shader hash -> textureFetchMask & 0x7FFFFFFF, from the NRO's shader table (--plain-guess).
PLAIN_GUESS = {}
# banjo-nx (2026-11-20): --round-guess (the GPU rounds' run-time words for lists made before them).
ROUND_GUESS = False


def load_plain_guess(table):
    """shader_cache_switch.cpp's entries: { hash, dxilOffset, dxilSize, spirvOffset, spirvSize, specConstantsMask,
    vertexFetchMemoryMask, textureFetchMask, ... } (renut_engine/gpu/shaders/shader_cache.h)."""
    for m in re.finditer(r'\{ 0x([0-9A-Fa-f]+), (?:[0-9]+, ){4}(?:0x[0-9A-Fa-f]+|[0-9]+), (?:0x[0-9A-Fa-f]+|[0-9]+), '
                         r'(0x[0-9A-Fa-f]+|[0-9]+),', open(table, encoding='utf-8').read()):
        mask = int(m.group(2), 0) & 0x7FFFFFFF
        if mask:
            PLAIN_GUESS[int(m.group(1), 16)] = mask
    return len(PLAIN_GUESS)


def config_specs(prefix, defaults, sspec):
    """A stage's constants and the configuration's A/B variants of them (the keys' state does not decide these)."""
    # banjo_deko3d_early_hoist off (constant 907 = 0) too, for the pixel shaders that have it
    sspecs = [sspec]
    if prefix == 'ps' and any(cid == 907 for cid, _ in defaults):
        sspecs.append({**sspec, 907: 0})
    # banjo_deko3d_txq_constants off (constant 908 = 0, 2026-10-19) too, for the pixel shaders that have it
    if prefix == 'ps' and any(cid == 908 for cid, _ in defaults):
        sspecs += [{**s, 908: 0} for s in list(sspecs)]
    # banjo_deko3d_gpr32 on (constant 910 = 1, 2026-10-19, an A/B) too, for the pixel shaders that have it
    if prefix == 'ps' and any(cid == 910 for cid, _ in defaults):
        sspecs += [{**s, 910: 1} for s in list(sspecs) if 908 not in s]
    # banjo_deko3d_light_branch on (constant 911 = 1, 2026-10-20, an A/B) too, for the pixel shaders that have it;
    # 2026-10-20 evening: with gpr32 on as well (910 = 1 and 911 = 1: the fur family is on both lists), for the
    # A/B pack that measures both in one run (banjo_renut_ab_targets "15,16").
    if prefix == 'ps' and any(cid == 911 for cid, _ in defaults):
        sspecs += [{**s, 911: 1} for s in list(sspecs) if 908 not in s]
    # sasrt-nx (2026-11-08, sasrt_smaa_replaces_fxaa): the FXAA pass as a copy (constant 930 = 1) too, for the pixel
    # shader that has it (on in sasrt_switch.toml; the variant without it for the key's off configs)
    if prefix == 'ps' and any(cid == 930 for cid, _ in defaults):
        sspecs += [{**s, 930: 1} for s in list(sspecs)]
    # banjo_deko3d_skin_once on (constant 913 = 1, 2026-10-20, an A/B) too, for the vertex shaders that have it
    if prefix == 'vs' and any(cid == 913 for cid, _ in defaults):
        sspecs += [{**s, 913: 1} for s in list(sspecs)]
    return sspecs


def res_copies(pipelines, odd_heights=False):
    """ssasr-nx (2026-12-02, --res-copies): each pipeline with a fetch at scale code 4 or 6 (constants 1350-1355: four bits
    a fetch, 8 | code; constant 1350 + 2d + r // 8, nibble r % 8, for fetch r's word of dimension d) as other internal
    heights draw it: 720 lines (code 0: those nibbles 8, and the draw 1x, so bit 31 of 926 when every fetch's code is then
    0: render/draw.cpp SasrtPlainFetchMask) and 1080 lines (code 2, not an exact code: those nibbles left out); with
    odd_heights also with each set of the scaled fetches' texel step bits cleared (1401 bit r for the 2D word, 1402 for
    the 3D one: the 480 / 640 / 641-line heights and the odd sizes of 38 others). [(source index, (hashes, spec))]."""
    out = []
    for i, (h, sp) in enumerate(pipelines):
        if h[1] == '0' * 16:
            continue  # no pixel shader: no 926 and no scale nibbles (render/draw.cpp, both pixel-shader words)
        nibbles = [(k, n, (sp.get(k, 0) >> (4 * n)) & 15) for k in range(1350, 1356) for n in range(8)]
        scaled = [(k, n) for k, n, nib in nibbles if nib in (0xC, 0xE)]
        # the console's 720-line race (out/console_runs/t102_h720): every target is 1x there, so a draw that samples
        # only code-0 textures (at 612 lines drawn into a scaled target: bit 31 clear) gets bit 31 too
        one_x = all(nib in (0, 8, 0xC, 0xE) for _, _, nib in nibbles) and not sp.get(926, 0) >> 31
        if not scaled and not one_x:
            continue
        made = []
        for to in (0x8, 0x0) if scaled else (0x8,):  # 720 lines, 1080 lines (only a scaled fetch changes there)
            s = dict(sp)
            for k, n in scaled:
                s[k] = (s[k] & ~(15 << (4 * n))) | (to << (4 * n))
            for k in range(1350, 1356):
                if k in s and not s[k]:
                    del s[k]
            if to == 0x8 and all(((s.get(k, 0) >> (4 * n)) & 15) in (0, 8) for k in range(1350, 1356) for n in range(8)):
                s[926] = s.get(926, 0) | 0x80000000
            made.append(s)
        if odd_heights:
            bits = []
            for k, n in scaled:
                d, r = (k - 1350) // 2, (k - 1350) % 2 * 8 + n
                if d < 2 and (sp.get(1401 + d, 0) >> r) & 1:
                    bits.append((1401 + d, r))
            subsets = [[b] for b in bits] + ([bits] if len(bits) > 1 else [])
            if len(bits) == 3:
                subsets += [[bits[0], bits[1]], [bits[0], bits[2]], [bits[1], bits[2]]]
            for sub in subsets:
                s = dict(sp)
                for c, r in sub:
                    s[c] &= ~(1 << r)
                    if not s[c]:
                        del s[c]
                made.append(s)
        unique = []
        for s in made:
            if s != sp and s not in unique:
                unique.append(s)
        out += [(i, (h, s)) for s in unique]
    return out


def sub_one_x_copies(pipelines, step_mask):
    """Port 940 (mua2-nx d16a208d, 2026-12-15, --sub-one-x): each pipeline with a pixel shader and bit 31 of 926 (sasrt_gpu_one_x: set only
    when resolution_scale is 1.0, render/draw.cpp) as dynamic resolution below 720 lines draws it: bit 31 clear, and
    also with the texel step bits of step_mask cleared in 1401 where set (run E2 against run D, the same hashes: of
    116 new console records, 100 differ by bit 31 only or with 1401's 0x140, 11 more by 926's 0x140 too, also made).
    [(source
    index, (hashes, spec))]."""
    out = []
    for i, (h, sp) in enumerate(pipelines):
        if h[1] == '0' * 16 or not sp.get(926, 0) >> 31:
            continue
        a = dict(sp)
        a[926] = sp[926] & 0x7FFFFFFF
        if not a[926]:
            del a[926]
        made = [a]
        if step_mask and sp.get(1401, 0) & step_mask:
            b = dict(a)
            b[1401] = sp[1401] & ~step_mask
            if not b[1401]:
                del b[1401]
            made.append(b)
        if step_mask and sp[926] & step_mask:
            for base in list(made):  # the same fetches no longer plain (926's bits of those fetches clear too)
                c = dict(base)
                c[926] = c.get(926, 0) & ~step_mask
                if not c[926]:
                    del c[926]
                made.append(c)
        out += [(i, (h, m)) for m in made if m != sp]
    return out


# Port 1134 (BAO-NX's --layout-cross and --checkpoint, gracemeria-nx's installer/shader_cover.js, cars2-nx's
# tools/cars2_base_dksh.py, one form of the three, 2026-12-26): the stand-ins of shaders and pairings no list has. A draw
# whose own variant is missing draws with a generic one, and stops for its compile when that is missing too; a generic
# variant keeps what plume's genericDrops leaves: the vertex kill (914), the raw vertex inputs (1430 and up; port 1133 takes
# the plain ones instead) and the targets' gamma, bias and clamp (924, 925, 927, 990).
TARGET_CONSTANTS = (924, 925, 927, 990)


def stand_ins(prefix, defaults, base, shipped_only=False):
    """A shader's generic variants with `base` (what the draw's layout or targets give it): config_specs' (shipped_only: its
    first, the shipped configuration's) and, where the shader has the vertex kill's constant, each with it
    (render/pipeline.cpp gives 914 = 1 with a pixel shader and no geometry shader only)."""
    specs = config_specs(prefix, defaults, base)
    if shipped_only:
        specs = specs[:1]
    if any(cid == 914 for cid, _ in defaults):
        specs += [{**s, 914: 1} for s in specs]
    return specs


def read_layouts(path):
    """The distinct vertex layouts of a list's records: [(strides, elements)], elements (location, format, slot, offset),
    as read_raw_inputs reads them (BAO-NX's read_declarations)."""
    data = open(path, 'rb').read()
    magic, _, key_size, streams = struct.unpack_from('<4sIII', data, 0) if len(data) >= 16 else (b'', 0, 0, 0)
    if magic != b'RNPL' or streams != RAW_STREAMS:
        sys.exit(f'deko3d_variant_cache: {path}: not a pipeline list')
    out, at = {}, 16
    while at + 4 <= len(data):
        (size,) = struct.unpack_from('<I', data, at)
        at += 4
        end = at + size
        if end > len(data) or size < key_size + RAW_STREAMS * 5 + 4:
            break
        p = at + key_size
        strides = []
        for _ in range(RAW_STREAMS):
            strides.append(struct.unpack_from('<I', data, p + 1)[0] if data[p] else 0)
            p += 5
        (count,) = struct.unpack_from('<I', data, p)
        p += 4
        elements = []
        for _ in range(count):
            if p >= end or p + 1 + data[p] + 20 > end:
                sys.exit(f'deko3d_variant_cache: {path}: a record at byte {at} whose vertex elements run past its end')
            p += 1 + data[p] + 4  # (the name and its index)
            elements.append(struct.unpack_from('<4I', data, p))
            p += 16
        out[(tuple(strides), tuple(elements))] = True
        at = end
    return list(out)


def layout_specs(text, defaults, layouts, formats):
    """The raw input constants a vertex shader gets from each layout that feeds every raw input it reads, one dict a distinct
    set (BAO-NX; gracemeria-nx infers the same from the listed shaders that read as much or more)."""
    locations = {int(n) for n in re.findall(r'const uint g_rv(\d+) = ', text)}
    declared, out = {c for c, _ in defaults}, {}
    if locations:
        for strides, elements in layouts:
            if locations <= {e[0] for e in elements}:
                spec = {k: v for k, v in raw_constants(locations, strides, elements, formats).items() if k in declared}
                if spec:
                    out[tuple(sorted(spec.items()))] = spec
    return list(out.values())


def target_specs(paths):
    """The distinct sets of the targets' constants (TARGET_CONSTANTS) the lists' draws have, their generic pipelines' too."""
    out = {}
    for path in paths:
        for (_, ps), spec in read_list(path, False, ()):
            s = {k: spec[k] for k in TARGET_CONSTANTS if spec.get(k)}
            if ps != '0' * 16 and s:
                out[tuple(sorted(s.items()))] = s
    return list(out.values())


def main():
    ap = argparse.ArgumentParser()
    # ssasr-nx (2026-12-01): the variants a mode switch makes. The first internal
    # height of a session takes scale code 4 (render/surfaces.cpp CodeForHeightLocked), whichever mode it boots in; after
    # a switch between handheld and docked the other height takes code 6. A fetch's code is in constants 1350-1355 (4
    # bits a fetch: 8 | the code; render/draw.cpp, ssasr_gpu_fetch_scale_spec), and nothing else in a key depends on it
    # (the texel step words are known at every size at both heights: every guest size 1-2048 checked at 612 and 837
    # lines). So 4:6 adds, for each pipeline with a fetch at code 4, the same pipeline at code 6: what the NRO asks for
    # after docking or undocking mid-session. Repeatable (6:4 for a list recorded after a switch).
    ap.add_argument('--code-copy', action='append', default=[], metavar='A:B',
                    help='each pipeline with a fetch at scale code A also at code B (constants 1350-1355)')
    # ssasr-nx (2026-12-02): the
    # variants another internal height asks for. render/surfaces.cpp CodeForHeightLocked gives 720 lines code 0 (1x)
    # and 1080 lines code 2 (3/2, not an exact code: no scale nibble), every other height code 4 or 6 (the lists'
    # own); the texel step words (1401 / 1402) are known at every height for the targets' sizes (RenderScale::Size of
    # 1280x720 and its halvings; scratchpad texel_targets.py) but at 480, 640 and 641 lines, and for some odd sizes at
    # 38 heights (--res-odd-heights: each scaled fetch's bits also cleared).
    ap.add_argument('--dksh-dict', default=None,
                    help='write a version 2 cache: every variant a zstd frame against this dictionary '
                         '(tools/deko3d_dksh_dict.py; banjo_renut_deko3d.cpp reads it from 1.0.2 on)')
    ap.add_argument('--dksh-level', type=int, default=19, help="with --dksh-dict: zstd's level")
    # ssasr-nx (2026-12-02): the release NRO (SSASR_NO_AB) never asks for an A/B half's variant: the installer's lists
    # without them (each record's own pipeline, config_specs' first variant). The 1.0.2 console races at 612, 720 and
    # 1080 lines asked only for variants in that set (with --res-copies): 99.9 %, 100 %, 100 %.
    ap.add_argument('--shipped-only', action='store_true',
                    help="only the shipped configuration's variants (no A/B halves, no configuration alternates)")
    ap.add_argument('--res-copies', action='store_true',
                    help='each pipeline with a fetch at scale code 4 or 6 also as 720 and 1080 lines draw it')
    ap.add_argument('--sub-one-x', action='store_true',
                    help="port 940 (mua2-nx): each listed pipeline with 926's bit 31 also as dynamic resolution below 720 draws it "
                         "(bit 31 clear; also with --sub-one-x-step-mask's 1401 bits clear)")
    ap.add_argument('--sub-one-x-step-mask', type=lambda v: int(v, 0), default=0x140,
                    help="with --sub-one-x: 1401's texel step bits that also change (default 0x140, from mua2-nx's run E2's list)")
    ap.add_argument('--res-odd-heights', action='store_true',
                    help="with --res-copies: also with the scaled fetches' texel step bits (1401 / 1402) cleared")
    ap.add_argument('--generic', action='store_true',
                    help="also every GLSL file's generic variant (2026-10-21, banjo_deko3d_async_variants: what a draw "
                         "uses while its own variant compiles in the background; no constant of the key's state, the "
                         "configuration's A/B ones as for the pipelines)")
    ap.add_argument('--variants', action='append', default=[])
    ap.add_argument('--list', action='append', default=[], help="a Renut pipeline list (renut_pipeline_list)")
    # ssasr-nx (2026-12-02):
    # tools/deko3d_variant_predict.py's output, the pipelines it predicts from a short play's list: one a line,
    # "vs HASH ps HASH id=value ..." with read_list's ids (the flags -1 to -3 too), taken as read_list gives them.
    ap.add_argument('--predicted', action='append', default=[],
                    help='predicted pipelines (tools/deko3d_variant_predict.py), compiled like the lists\' own')
    ap.add_argument('--raw-inputs', action='append', default=[],
                    help='pgr3-nx: a pipeline list of a build with pgr3_gpu_raw_vertex_inputs: its layouts give the vertex shaders\' raw input constants')
    ap.add_argument('--layout-cross', action='append', default=[], metavar='LIST',
                    help="port 1134 (BAO-NX): every vertex shader's stand-in with each vertex layout of this pipeline list "
                         "that feeds all its raw inputs (repeatable; a big set: Batman's 48,358 variants, 95 MB). Since port "
                         "1133 a draw without it takes the plain one --generic makes, a few vertex fetches slower")
    ap.add_argument('--target-cross', action='append', default=[], metavar='LIST',
                    help="port 1134 (cars2-nx): every pixel shader's stand-in with each set of the targets' gamma, bias and "
                         "clamp constants (924, 925, 927, 990) this list's draws have (repeatable)")
    ap.add_argument('--checkpoint', default=None, metavar='FILE',
                    help='port 1134 (BAO-NX): each compiled variant is also appended to this file (a cache file itself), and '
                         'a run started again with it goes on from there')
    ap.add_argument('--predicted-min-score', type=float, default=0.0,
                    help='only the predicted pipelines scored at least this (the size against the coverage)')
    ap.add_argument('--glsl', default=os.path.join(ROOT, 'out', 'deko3d_shaders', 'glsl_opt'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'out', 'deko3d_shaders', 'deko3d_shaders.bin'))
    ap.add_argument('--merge', default=None, help='an existing cache whose entries are kept')
    ap.add_argument('--plain-guess', default=None,
                    help="port 44: the NRO's shader table (app/out/renut_switch*/shader_cache_switch.cpp): each list "
                         "pixel shader's variant with every fetch plain (constant 926), for lists made before the "
                         "plain-fetch key")
    ap.add_argument('--dry-run', action='store_true', help='count the variants (and the merged cache entries among them)')
    ap.add_argument('--earlykill-ab', action='store_true',
                    help='vivapinata-nx (2026-11-12): also every pixel variant with constant 977 = 1 (the alpha test '
                         'moved up: vivapinata_shader_earlykill, A/B 152)')
    ap.add_argument('--noearly-ab', action='store_true',
                    help='vivapinata-nx (2026-11-12): also every pixel variant with constant 976 = 0 (the early alpha '
                         'test skipped: vivapinata_shader_noearly, A/B 151)')
    ap.add_argument('--round-ab', action='store_true',
                    help='vivapinata-nx (2026-11-12): also every pixel variant with constant 975 = 0, the shader '
                         "round's A/B off half (vivapinata_shader_round, A/B 150)")
    ap.add_argument('--round-guess', action='store_true',
                    help="banjo-nx (2026-11-20): for lists made before the GPU rounds, each guessed plain-fetch variant also "
                         "with the rounds' run-time words of its plain fetches (950/958/966 + r) and with 926's bit 31")
    ap.add_argument('--sasrt-guess', action='store_true',
                    help='sasrt-nx (2026-11-08): each listed pipeline also with the third round\'s guessable key words '
                         '(constant 932 = 5, the register cap of the listed pixel shaders): lists made before them')
    ap.add_argument('--prune', action='store_true',
                    help='keep only the variants of these lists (a merged cache gives its compiled code, not its other '
                         'entries): for a package')
    ap.add_argument('--alpha-guess', default=','.join(map(str, ALPHA_GUESS)),
                    help='903 values also made for a list pipeline with no alpha function recorded ("" for none)')
    ap.add_argument('--blend-skip', action='store_true',
                    help="keep the lists' blend skip (banjo_renut_blend_skip = true); by default it is left out")
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) - 2))
    ap.add_argument('--export-variants', default=None,
                    help="write every variant as '<vs|ps>_<HASH> <id>=<value>,...' (the constants that differ from the "
                         "shader's defaults, ids ascending): the banjo-nx installer's list. Metadata only (shader hashes "
                         "and numbers); each line is checked to give its key again from the GLSL")
    ap.add_argument('--export-all', default=None,
                    help="port 1134 (BAO-NX): --export-variants' form for an installer's second list, the stand-ins of "
                         "--layout-cross and --target-cross with it: compiled in the page, not prepared at every start")
    ap.add_argument('--no-census-halves', action='store_true',
                    help='ssasr-nx (2026-11-30): leave out the off halves of A/B 306-315 (a base cache; a first run '
                         'records the keys the A/B asks for). Port 461: the default')
    ap.add_argument('--census-halves', action='store_true',
                    help="port 461: the off halves of A/B 306-315 too (ssasr-nx's default; for a console A/B run of them)")
    ap.add_argument('--census-batch-off', action='store_true',
                    help='ssasr-nx (2026-12-01): with --no-census-halves, still the variant with the whole batch off (A/B '
                         '316: the off half of the measurement run)')
    ap.add_argument('--drop', default='',
                    help="pgr3-nx (2026-12-03): constant ids taken out of every pipeline's variants ('1350-1355,1404'): "
                         "features the lists were recorded with that the shipped settings now leave off")
    ap.add_argument('--runtime-log', action='append', default=[],
                    help="a console's renut log: the run-time variants it names (base size and hash) are added")
    a = ap.parse_args()
    import uam_age  # port 2095
    uam_age.warn(UAM)
    if a.export_variants and a.export_all:
        sys.exit('deko3d_variant_cache: --export-variants or --export-all, one a run')
    if a.export_variants and (a.layout_cross or a.target_cross):  # port 1134 (19 thousand lines took a console 24 s)
        sys.exit('deko3d_variant_cache: --layout-cross / --target-cross are not for --export-variants\' prepare list (the '
                 'console would load them all at every start): --export-all writes them')
    global ROUND_GUESS, NO_HALVES, BATCH_OFF
    ROUND_GUESS = a.round_guess
    NO_HALVES = a.no_census_halves or not a.census_halves  # port 461
    BATCH_OFF = a.census_batch_off

    glsl_cache = {}
    signature = {}  # name -> 'size:mtime_ns' of the GLSL file (the key memo below is by it)

    def glsl_of(prefix, h):
        """The shader's GLSL and its constants' defaults (None when there is no GLSL)."""
        name = f'{prefix}_{h}.glsl'
        if name not in glsl_cache:
            p = os.path.join(a.glsl, name)
            raw = open(p, 'rb').read() if os.path.isfile(p) else None
            text = raw.decode('utf-8') if raw is not None else None
            glsl_cache[name] = (text, spec_defaults(text)) if text is not None else None
            if text is not None:
                st = os.stat(p)
                # Port 722 (FNV-NX v1.1, its 6b932cf): the content's hash too. A tree copied or restored from an archive
                # can give another GLSL the same size and time: its memo's keys were another text's (a wrong variant).
                signature[name] = f'{st.st_size}:{st.st_mtime_ns}:{hashlib.sha256(raw).hexdigest()}'
        return glsl_cache[name]

    # The variant keys of earlier runs (FNV-1a of each variant's text in pure Python was most of a run's time): by the
    # GLSL file's name, size and modification time and the defines. Build tree only (out/deko3d_shaders).
    memo_path = os.path.join(ROOT, 'out', 'deko3d_shaders', 'variant_keys.json')
    try:
        memo = json.load(open(memo_path, encoding='utf-8'))
    except (OSError, ValueError):
        memo = {}
    memo_new = {}

    pipelines = []
    if a.plain_guess:  # port 44
        print(f'deko3d_variant_cache: plain-fetch guesses for {load_plain_guess(a.plain_guess)} pixel shaders')
    for path in a.list:
        pipelines += read_list(path, a.blend_skip, tuple(int(x) for x in a.alpha_guess.split(',') if x),
                               primary_only=a.shipped_only)
    if a.sasrt_guess:  # sasrt-nx (2026-11-08): the third round's key words as race draws have them (sasrt_guess)
        pipelines += [(h, sasrt_guess(h, sp)) for h, sp in list(pipelines)]
    if a.noearly_ab:  # vivapinata-nx (2026-11-12): each pixel shader's variant also with 976 = 0 (A/B 151's on half)
        pipelines += [(h, {**sp, 976: 0}) for h, sp in list(pipelines) if h[1] != '0' * 16 and 976 not in sp]
    if a.earlykill_ab:  # vivapinata-nx (2026-11-12): each pixel shader's variant also with 977 = 1 (A/B 152's on half)
        pipelines += [(h, {**sp, 977: 1}) for h, sp in list(pipelines) if h[1] != '0' * 16 and 977 not in sp]
    if a.round_ab:  # vivapinata-nx (2026-11-12): each pixel shader's variant also with 975 = 0 (A/B 150's off half)
        pipelines += [(h, {**sp, 975: 0}) for h, sp in list(pipelines) if h[1] != '0' * 16 and 975 not in sp]
    for pair in a.code_copy:  # ssasr-nx (2026-12-01): see --code-copy
        src, dst = (int(x) for x in pair.split(':'))
        added = []
        for h, sp in list(pipelines):
            new_sp, changed = dict(sp), False
            for k in range(1350, 1356):
                v = sp.get(k, 0)
                out = 0
                for n in range(8):
                    nib = (v >> (4 * n)) & 15
                    if nib == (8 | src):
                        nib, changed = 8 | dst, True
                    out |= nib << (4 * n)
                if k in sp:
                    new_sp[k] = out
            if changed:
                added.append((h, new_sp))
        pipelines += added
        print(f'deko3d_variant_cache: --code-copy {src}:{dst}: {len(added)} pipelines with a fetch at scale code {src} '
              f'also at code {dst}')
    predicted_at = set()  # the --predicted pipelines' places: the shipped configuration's variant only (no A/B ones)
    for path in a.predicted:
        n = 0
        for line in open(path, encoding='utf-8'):
            parts = line.split()
            if len(parts) < 4 or parts[0] != 'vs' or parts[2] != 'ps':
                continue
            pairs = [p.partition('=') for p in parts[4:]]
            score = next((float(v) for k, _, v in pairs if k == 'score'), 1.0)
            if score < a.predicted_min_score:
                continue
            spec = {int(k): int(v) & 0xFFFFFFFF for k, _, v in pairs if k != 'score'}
            predicted_at.add(len(pipelines))
            pipelines.append(((parts[1], parts[3]), spec))
            n += 1
        print(f'deko3d_variant_cache: {n} predicted pipelines from {path}')
    if a.res_copies:  # ssasr-nx (2026-12-02): see --res-copies; the copies are the shipped configuration's only
        added = res_copies(pipelines, a.res_odd_heights)
        for src, item in added:
            predicted_at.add(len(pipelines))
            pipelines.append(item)
        print(f'deko3d_variant_cache: --res-copies: {len(added)} pipelines as other internal heights draw them')
    if a.sub_one_x:  # port 940 (mua2-nx, 2026-12-15): see --sub-one-x; the shipped configuration's variant only
        # of each list record's own pipeline only (the A/B halves and guesses would add about 3,200 for nothing seen)
        seen = {(h, tuple(sorted(sp.items()))) for h, sp in pipelines}
        primary = []
        for path in a.list:
            primary += read_list(path, a.blend_skip, primary_only=True)
        added = [(src, item) for src, item in sub_one_x_copies(primary, a.sub_one_x_step_mask)
                 if (item[0], tuple(sorted(item[1].items()))) not in seen]
        uniq = {}
        for src, item in added:
            uniq.setdefault((item[0], tuple(sorted(item[1].items()))), item)
        for item in uniq.values():
            predicted_at.add(len(pipelines))
            pipelines.append(item)
        print(f'deko3d_variant_cache: --sub-one-x: {len(uniq)} pipelines as dynamic resolution below 720 draws them')
    for path in a.variants:
        for line in open(path, encoding='utf-8', errors='replace'):
            parts = line.split()
            if len(parts) < 4 or parts[0] != 'vs' or parts[2] != 'ps':
                continue
            spec = {}
            for p in parts[4:]:
                k, _, v = p.partition('=')
                if k.isdigit() and v.isdigit():
                    spec[int(k)] = int(v) & 0xFFFFFFFF
            spec[FLAG_TESS] = 1  # the log has render/pipeline.cpp's constants (904 among them) as they were
            # 2026-10-19: the line's depth control (after '|': "depth XXXXXXXX") gives constant 909 for lines written
            # before the renderer logged it (banjo_deko3d_early_z).
            if 'depth' in parts:
                at = parts.index('depth')
                if at + 1 < len(parts):
                    try:
                        spec[FLAG_DEPTH_WRITES] = depth_writes(int(parts[at + 1], 16))
                    except ValueError:
                        pass
            # 2026-10-20: "gs N" (a point sprite or rectangle list pipeline: the geometry shader reads every output,
            # so no 905 / 906); lines without it are taken as having none.
            if 'gs' in parts:
                at = parts.index('gs')
                if at + 1 < len(parts) and parts[at + 1].isdigit():
                    spec[FLAG_GS] = int(parts[at + 1])
            pipelines.append(((parts[1], parts[3]), spec))
    if a.raw_inputs:  # pgr3-nx (2026-12-15): see read_raw_inputs
        raw = {}
        for path in a.raw_inputs:
            for vs, sets in read_raw_inputs(path, a.glsl).items():
                for s in sets:
                    if s not in raw.setdefault(vs, []):
                        raw[vs].append(s)
        out, unknown = [], set()
        predicted_old, predicted_at = predicted_at, set()
        for i, (h, sp) in enumerate(pipelines):
            if any(1430 <= k < 1480 for k in sp) or h[0] == '0' * 16:
                sets = [{}]
            elif h[0] in raw:
                sets = raw[h[0]]
            else:
                sets = [{}]
                unknown.add(h[0])
            for s in sets:
                if i in predicted_old:
                    predicted_at.add(len(out))
                out.append((h, {**sp, **s}))
        print(f'deko3d_variant_cache: --raw-inputs: layouts of {len(raw)} vertex shaders; {len(unknown)} others in these pipelines have none known')
        pipelines = out
    # pgr3-nx (2026-12-03): --drop, the constants of features the shipped settings now leave off taken out of every
    # pipeline (the lists were recorded with them on; the game asks for the variants without them).
    if a.drop:
        ids = set()
        for part in a.drop.split(','):
            lo, _, hi = part.partition('-')
            ids.update(range(int(lo), int(hi or lo) + 1))
        dropped = sum(1 for _, sp in pipelines if ids & sp.keys())
        pipelines = [(h, {k: v for k, v in sp.items() if k not in ids}) for h, sp in pipelines]
        print(f'deko3d_variant_cache: --drop {a.drop}: {dropped} of {len(pipelines)} pipelines had one of them')
    # banjo-nx (2026-11-22): --runtime-log alone is enough (a small cache of a level's misses, appended to the card's).
    if not pipelines and not a.generic and not a.runtime_log and not a.layout_cross and not a.target_cross:
        sys.exit('deko3d_variant_cache: no pipelines (--list, --variants or --runtime-log)')

    todo = {}

    names = {}  # 2026-10-20: what each variant is, for a short list of the ones compiled
    seen = set()  # (shader, defines) already hashed
    missing = 0
    lines = len(pipelines)
    for at, ((vs_hash, ps_hash), spec) in enumerate(pipelines):
        vs_shader = glsl_of('vs', vs_hash)
        no_ps = ps_hash == '0000000000000000'
        ps_shader = None if no_ps else glsl_of('ps', ps_hash)
        for prefix, h, stage in (('vs', vs_hash, 'vert'), ('ps', ps_hash, 'frag')):
            if h == '0000000000000000':
                continue
            shader = vs_shader if prefix == 'vs' else ps_shader
            if shader is None:
                missing += 1
                continue
            sspec = stage_spec(prefix, spec, vs_shader[0] if vs_shader else None,
                               ps_shader[0] if ps_shader else None, not no_ps)
            sspecs = list(round_vs_specs(prefix, config_specs(prefix, shader[1], sspec)))
            if at in predicted_at or a.shipped_only:
                sspecs = sspecs[:1]  # config_specs' first: the shipped configuration's (the others are A/B halves)
            if a.generic:
                # port 253 (rr6-nx, 2026-11-22, its synced build's console run cache1): with --generic, each pipeline's
                # own generic variant too: its constants without the ones plume drops for it (genericDrops), what the
                # prebuild builds the pipeline with while the full variant compiles in the background. 926, 950-973 and
                # 977 are not dropped, so a list pipeline with them has a generic variant of its own, which the shader-
                # wide generic below is not: without it the prebuild compiled it, blocking, and every specialised
                # pipeline queued behind it (one took 354 s on core 3 in a race, 3 draws a frame on the generic pipeline
                # meanwhile).
                gens = [{k: v for k, v in s.items() if not generic_drops(k)} for s in sspecs]
                if GENERIC_WIDE:  # port 986: the wide generic variants too
                    gens += [{k: v for k, v in s.items() if not generic_drops_wide(k)} for s in sspecs]
                for g in gens:
                    if g not in sspecs:
                        sspecs.append(g)
            for sspec in sspecs:
                defines = variant_defines(shader[1], sspec)
                if (prefix, h, defines) in seen:
                    continue
                seen.add((prefix, h, defines))
                name = f'{prefix}_{h}.glsl'
                mk = f'{name}|{signature[name]}|{defines}'
                key = memo.get(mk)
                if key is None:
                    key = fnv1a64(variant_text(shader[0], defines).encode('utf-8'))
                memo_new[mk] = key
                todo.setdefault(key, (key, stage, lambda g=shader[0], d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{name} {defines}')
    # 2026-10-21 (banjo_deko3d_async_variants): every shader's generic variant, so no draw waits for a compile: plume
    # draws with it (the key's state constants left out: the bools, 900, 901, 903-906, 909) while the draw's own variant
    # compiles in the background.
    if a.generic:
        gen_added = 0
        for name in sorted(os.listdir(a.glsl)):
            m = re.fullmatch(r'(vs|ps)_([0-9A-F]{16})\.glsl', name)
            if not m:
                continue
            prefix, h = m.group(1), m.group(2)
            shader = glsl_of(prefix, h)
            if shader is None:
                continue
            for sspec in stand_ins(prefix, shader[1], {}):  # port 1134: the vertex kill's (914) too
                defines = variant_defines(shader[1], sspec)
                if (prefix, h, defines) in seen:
                    continue
                seen.add((prefix, h, defines))
                mk = f'{name}|{signature[name]}|{defines}'
                key = memo.get(mk)
                if key is None:
                    key = fnv1a64(variant_text(shader[0], defines).encode('utf-8'))
                memo_new[mk] = key
                todo.setdefault(key, (key, 'vert' if prefix == 'vs' else 'frag',
                                      lambda g=shader[0], d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{name} {defines} (generic)')
                gen_added += 1
        print(f'deko3d_variant_cache: generic variants: {gen_added} the lists did not have')
    if a.layout_cross or a.target_cross:  # port 1134
        layouts = {}
        for path in a.layout_cross:
            layouts.update(dict.fromkeys(read_layouts(path)))
        targets, formats = target_specs(a.target_cross), render_formats()
        cross_added, vertex_shaders, no_layout = {'vs': 0, 'ps': 0}, 0, 0
        for name in sorted(os.listdir(a.glsl)):
            m = re.fullmatch(r'(vs|ps)_([0-9A-F]{16})\.glsl', name)
            shader = glsl_of(m.group(1), m.group(2)) if m else None
            if shader is None:
                continue
            prefix, h = m.groups()
            if prefix == 'vs':
                bases = layout_specs(shader[0], shader[1], layouts, formats) if a.layout_cross else []
                vertex_shaders += 1
                no_layout += not bases
            else:
                bases = targets
            for sspec in (s for base in bases for s in stand_ins(prefix, shader[1], base, a.shipped_only)):
                defines = variant_defines(shader[1], sspec)
                if (prefix, h, defines) in seen:
                    continue
                seen.add((prefix, h, defines))
                mk = f'{name}|{signature[name]}|{defines}'
                key = memo.get(mk)
                if key is None:
                    key = fnv1a64(variant_text(shader[0], defines).encode('utf-8'))
                memo_new[mk] = key
                todo.setdefault(key, (key, 'vert' if prefix == 'vs' else 'frag',
                                      lambda g=shader[0], d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{name} {defines}')
                cross_added[prefix] += 1
        if a.layout_cross:
            print(f'deko3d_variant_cache: --layout-cross: {vertex_shaders} vertex shaders x {len(layouts)} layouts: '
                  f'{cross_added["vs"]} stand-ins more; {no_layout} shaders no layout packs')
        if a.target_cross:
            print(f'deko3d_variant_cache: --target-cross: {len(targets)} sets of target constants: {cross_added["ps"]} '
                  f'pixel stand-ins more')
    # 2026-10-20: the variants a console compiled in play, from its renut logs ("uam: run-time variant (stage S, N bytes,
    # base M bytes HASH): defines"): the shader is the GLSL file of M bytes whose FNV-1a 64 is HASH, the variant's
    # defines the first ascending run of the line's constants (as plume inserted them after the first line).
    rt_added = rt_unmatched = rt_known = 0
    if a.runtime_log:
        by_size = {}
        for name in os.listdir(a.glsl):
            if re.fullmatch(r'(vs|ps)_[0-9A-F]{16}\.glsl', name):
                by_size.setdefault(os.path.getsize(os.path.join(a.glsl, name)), []).append(name)
        fnv_of = {}
        rt_re = re.compile(r'run-time variant \(stage (\d+), \d+ bytes, base (\d+) bytes ([0-9a-f]{16})\): (.*)$')
        for path in a.runtime_log:
            for line in open(path, encoding='utf-8', errors='replace'):
                m = rt_re.search(line)
                if not m:
                    continue
                stage, size, want = int(m.group(1)), int(m.group(2)), int(m.group(3), 16)
                match = None
                for name in by_size.get(size, []):
                    if name not in fnv_of:
                        fnv_of[name] = fnv1a64(open(os.path.join(a.glsl, name), 'rb').read())
                    if fnv_of[name] == want:
                        match = name
                        break
                if match is None:
                    rt_unmatched += 1
                    continue
                defines, last = '', -1
                for item in [x.strip() for x in m.group(4).split(';') if x.strip()]:
                    parts = item.split()
                    if len(parts) != 2 or not parts[0].isdigit() or int(parts[0]) <= last:
                        break
                    last = int(parts[0])
                    defines += f'#define SPIRV_CROSS_CONSTANT_ID_{parts[0]} {parts[1]}\n'
                prefix = match[:2]
                if (prefix, match[3:19], defines) in seen:
                    rt_known += 1  # the lists made this variant already
                    continue
                seen.add((prefix, match[3:19], defines))
                text = open(os.path.join(a.glsl, match), 'rb').read().decode('utf-8')
                key = fnv1a64(variant_text(text, defines).encode('utf-8'))
                todo.setdefault(key, (key, 'vert' if stage == 0 else 'frag',
                                      lambda g=text, d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{match} {defines}')
                rt_added += 1
        print(f'deko3d_variant_cache: run-time log variants: {rt_added} added, {rt_known} the lists had already, '
              f'{rt_unmatched} without their GLSL (another shader package)')
    os.makedirs(os.path.dirname(memo_path), exist_ok=True)
    json.dump(dict(memo, **memo_new), open(memo_path + '.tmp', 'w', encoding='utf-8'))
    os.replace(memo_path + '.tmp', memo_path)

    a.export_variants = a.export_variants or a.export_all  # port 1134
    if a.export_variants:
        # 2026-10-22 (the banjo-nx installer, which compiles the variants in the player's browser): names[key] is
        # "<file> <the #define lines>"; written as ids and values, checked against the key.
        define_re = re.compile(r'#define SPIRV_CROSS_CONSTANT_ID_(\d+) (\d+)u\n')
        lines_out = []
        for key in sorted(todo):
            name = names.get(key)
            if name is None:
                sys.exit(f'deko3d_variant_cache: --export-variants: no name for {key:016X}')
            stem, _, rest = name.partition('.glsl ')
            rest = rest.replace(' (generic)', '')
            pairs = define_re.findall(rest)
            defines = ''.join(f'#define SPIRV_CROSS_CONSTANT_ID_{i} {v}u\n' for i, v in pairs)
            if defines != rest:
                sys.exit(f'deko3d_variant_cache: --export-variants: unexpected defines for {stem}: {rest!r}')
            # Port 722 (FNV-NX v1.1): the bytes as they are. The renderer hashes the packaged text verbatim; a text-mode
            # read on Windows turned CRLF into LF and gave another key.
            glsl = open(os.path.join(a.glsl, stem + '.glsl'), 'rb').read().decode('utf-8')
            actual = fnv1a64(variant_text(glsl, defines).encode('utf-8'))
            if actual != key:
                sys.exit(f'deko3d_variant_cache: --export-variants: {stem} {pairs} gives {actual:016X}, not {key:016X}')
            lines_out.append(f'{stem} ' + ','.join(f'{i}={v}' for i, v in pairs))
        with open(a.export_variants, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines_out) + '\n')
        print(f'deko3d_variant_cache: {len(lines_out)} variants written to {a.export_variants} (every key checked)')
    entries = read_cache(a.merge)
    if a.checkpoint:  # port 1134: what an earlier run compiled of these variants
        if os.path.isfile(a.checkpoint) and open(a.checkpoint, 'rb').read(24) != CHECKPOINT_HEAD:
            sys.exit(f'deko3d_variant_cache: {a.checkpoint} is not a checkpoint of this compiler: name another file or '
                     f'delete it')
        kept = read_cache(a.checkpoint)
        entries.update((k, v) for k, v in kept.items() if k in todo)
        print(f'deko3d_variant_cache: checkpoint {a.checkpoint}: {len(kept)} variants, '
              f'{sum(k in todo for k in kept)} of them of this run')
    if a.dry_run:
        known = sum(1 for key in entries if key in todo)
        print(f'deko3d_variant_cache: {lines} pipelines, {len(todo)} stage variants, {missing} stages without GLSL; '
              f'{known} of the {len(entries)} in the merged cache are among them')
        return 0
    work = [item for key, item in todo.items() if key not in entries]
    print(f'deko3d_variant_cache: {lines} pipelines, {len(todo)} stage variants ({len(work)} to compile, '
          f'{len(todo) - len(work)} in the merged cache), {missing} stages without GLSL')
    if a.merge and len(work) <= 32:
        for key, _, _ in work:  # 2026-10-20: the few a merge compiles, by name (what the lists alone did not give)
            print(f'  to compile: {key:016X} {names.get(key, "?")}')
    failed = 0
    checkpoint = None
    if a.checkpoint:  # written whole first: a run stopped inside a record leaves a tail that would hide the next ones
        write_cache(a.checkpoint, kept)
        checkpoint = open(a.checkpoint, 'ab')
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for i, (key, dksh, err) in enumerate(ex.map(compile_one, work)):
            if dksh is None:
                failed += 1
                if failed <= 10:
                    print(f'  uam failed for {key:016X}: {err}')
            else:
                entries[key] = dksh
                if checkpoint:
                    checkpoint.write(struct.pack('<QI', key, len(dksh)) + dksh)
                    checkpoint.flush()
            if (i + 1) % 200 == 0:
                print(f'  {i + 1}/{len(work)}', flush=True)
    if checkpoint:
        checkpoint.close()
    if a.prune:
        entries = {k: v for k, v in entries.items() if k in todo}
    dict_bytes = open(a.dksh_dict, 'rb').read() if a.dksh_dict else None
    size = write_cache(a.out, entries, dict_bytes, a.dksh_level, a.jobs)
    print(f'deko3d_variant_cache: {len(entries)} variants, {size >> 10} KB -> {a.out} ({failed} failed'
          + (f'; version 2, compressed at zstd {a.dksh_level} against {a.dksh_dict})' if dict_bytes else ')'))


if __name__ == '__main__':
    sys.exit(main())
