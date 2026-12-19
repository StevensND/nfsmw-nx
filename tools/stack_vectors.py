"""renut-ultimate (2026-12-14, game-code idea 268): vector loads and stores of stack slots written with the address the other stack accesses have.

The 360 moves a value between its vector and its float or integer registers through the stack: `addi r10,r1,96; stvx128 v0,r0,r10;
lfs f31,96(r1)`. The vector's address was (r10 & ~0xF), the float's r1 + 96: two addresses to the compiler, so the value went out to the
memory and came back (a load that has to wait for a store of another size is the slowest the Cortex-A57 has), and a vector stored and
loaded again did too. In a straight piece of code r10 is known to be r1 + 96, and the stack pointer is a multiple of 16 (the 360's calling
convention; tools/late_forms.py tells the compiler the same, RENUT_STACK_RANGE), so the mask does nothing: with one address for both the
compiler takes the value from the register. The store stays. A stack slot needs no store card either (game-code idea 92).

    ea = (ctx.r10.u32) & ~0xF;            ->  ea = REX_STACK_VEC_EA(r1l.u32, 96, (ctx.r10.u32) & ~0xF);
    ... REX_RAW_ADDR(ea) ...              ->  ... REX_STACK_VEC(r1l.u32, 96, ea) ...
    REX_CARD(ea), ...                     ->  REX_STACK_VEC_CARD(ea), ...

A float loaded from a slot that a vector was just stored to, with nothing in between that could change either, is the vector's lane: read
there, it never leaves the float unit (as a load it came through an integer register, two moves between the units):

    fb31.u32 = REX_LOAD_D_U32(r1l.u32, 96);  f31.f64 = SingleToDoublePure(fb31.u32);
                                          ->  f31.f64 = REX_STACK_LANE(ctx.v0, 3, SingleToDoublePure(fb31.u32));
    f0.f64 = REX_LOAD_D_F64ANY(r1l.u32, 100);
                                          ->  f0.f64 = REX_STACK_LANE_PLAIN(ctx.v0, 2, REX_LOAD_D_F64ANY(r1l.u32, 100));

Game-code idea 273 (2026-12-15): a whole-number word read back the same way (`stvx128 v0,r0,r10; lwz r9,100(r1)`: the flags of a vector
comparison, mostly) too. The Cortex-A57 hands a load the value of a 16-byte store only at its start or its middle; a word at 4 or 12
waits until the store is in the cache: three quarters of the time of the loops that did it in Beautiful Katamari.

    r9.u64 = REX_LOAD_D_U32(r1l.u32, 100);   ->  r9.u64 = REX_STACK_WORD(ctx.v0, 2, REX_LOAD_D_U32(r1l.u32, 100));

A late step of tools/post_codegen.py, in the generated files and in the copies; no line moves. CMake RENUT_STACK_VECTORS OFF (REX_STACK_VECTORS_OFF): the old
addresses. RENUT_LATE_FORMS_CHECK (a test build, for the PC or the Switch) compares both at every such access and says in its log how many it compared:
"[late forms] compared so far: ...". Until port 789 the PC's build compared none of them and said nothing, and a wrong lane went through.

  python tools/stack_vectors.py --gen app/generated [--restore]"""
import argparse
import glob
import os
import re
import sys

MARKER = '// rexglue ports: vector accesses of stack slots by the stack pointer (tools/stack_vectors.py)'
MACROS = MARKER + '''
#if defined(REX_STACK_VECTORS_OFF) || (!defined(REX_ADDR_D) && !defined(REX_STACK_RANGE_CHECK))  // (REX_ADDR_D: the Switch's)
#define REX_STACK_VEC_EA(r, d, old) (old)
#define REX_STACK_VEC(r, d, ea) REX_RAW_ADDR(ea)
#define REX_STACK_VEC_CARD(ea) REX_CARD(ea)
#define REX_STACK_LANE(v, n, old) (old)
#define REX_STACK_LANE_PLAIN(v, n, old) (old)
#define REX_STACK_WORD(v, n, old) (old)
#elif defined(REX_STACK_RANGE_CHECK)  // a test build, for the PC or the Switch, that looks whether it holds (cpu/banjo_hot_guest.cpp), and counts
extern "C" unsigned long long g_rex_stack_vectors_compared, g_rex_stack_lanes_compared;
extern "C" void RexStackVectorMismatch(unsigned by_r1, unsigned by_register) noexcept;
#define REX_STACK_VEC_EA(r, d, old) ({ const u32 rex_sv_ = (old); ++g_rex_stack_vectors_compared; if (rex_sv_ != (u32)((r) + (d))) [[unlikely]] RexStackVectorMismatch((u32)((r) + (d)), rex_sv_); rex_sv_; })
#define REX_STACK_VEC(r, d, ea) REX_RAW_ADDR(ea)
#define REX_STACK_VEC_CARD(ea) ((void)0)
extern "C" void RexStackLaneMismatch(double lane, double loaded) noexcept;
#define REX_STACK_LANE(v, n, old) ({ const double rex_sl_ = (old), rex_sm_ = rex::ppc::SingleToDoublePureF((v).f32[n]); ++g_rex_stack_lanes_compared; if (std::bit_cast<u64>(rex_sl_) != std::bit_cast<u64>(rex_sm_)) [[unlikely]] RexStackLaneMismatch(rex_sm_, rex_sl_); rex_sl_; })
#define REX_STACK_LANE_PLAIN(v, n, old) ({ const double rex_sl_ = (old), rex_sm_ = double((v).f32[n]); ++g_rex_stack_lanes_compared; if (std::bit_cast<u64>(rex_sl_) != std::bit_cast<u64>(rex_sm_)) [[unlikely]] RexStackLaneMismatch(rex_sm_, rex_sl_); rex_sl_; })
extern "C" void RexStackWordMismatch(unsigned lane, unsigned loaded) noexcept;
#define REX_STACK_WORD(v, n, old) ({ const u32 rex_sw_ = (old); ++g_rex_stack_lanes_compared; if (rex_sw_ != (v).u32[n]) [[unlikely]] RexStackWordMismatch((v).u32[n], rex_sw_); rex_sw_; })
#else
#define REX_STACK_VEC_EA(r, d, old) ((u32)((r) + (d)))
#define REX_STACK_VEC(r, d, ea) REX_ADDR_D(r, d)
#define REX_STACK_VEC_CARD(ea) ((void)0)
#define REX_STACK_LANE(v, n, old) (rex::ppc::SingleToDoublePureF((v).f32[n]))
#define REX_STACK_LANE_PLAIN(v, n, old) (double((v).f32[n]))
#define REX_STACK_WORD(v, n, old) ((v).u32[n])
#endif
// end of tools/stack_vectors.py
'''
R1 = r'(?:r1l|ctx\.r1|l_r1)'
REG = r'(?:ctx\.|l+_|t_)?r\d+'
SET = re.compile(r'^\t(%s)\.s64 = (%s)\.s64 \+ (-?\d+);$' % (REG, R1))
CONST = re.compile(r'^\t(%s)\.s64 = (-?\d+);$' % REG)
EA = re.compile(r'^\tea = (\((?:(%s)\.u32 \+ )?(%s)\.u32\) & ~0xF);$' % (R1, REG))
ACCESS = re.compile(r'^\t(?!.*REX_RAW_ADDR\(ea\).*REX_RAW_ADDR\(ea\)).*simde__m128i\*\)REX_RAW_ADDR\(ea\)')      # one vector load or store there
NAMES = re.compile(r'(?<![\w.])((?:ctx\.|l+_|t_)?r\d+l?)\b')
STOP = re.compile(r'^\S|\(ctx, base|^\tgoto |REX_CALL|PROMOTED_CALL|\bsub_[0-9A-F]{8}\b|REX_INL|REX_SITE|switch|setjmp|longjmp|REX_LOOP_BARRIER')
VSTORE = re.compile(r'simde_mm_storeu?_si128\(\(simde__m128i\*\)REX_STACK_VEC\([^,]+, (-?\d+), ea\), REX_BSWAP128\(simde_mm_load_si128\(\(simde__m128i\*\)((?:ctx\.|l+_|t_)?v\d+)\.u8\)\)\)')
VSET = re.compile(r'simde_mm_storeu?_\w+\((?:\(simde__m128i\*\))?((?:ctx\.|l+_|t_)?v\d+)\.|(?<![\w.])((?:ctx\.|l+_|t_)?v\d+)(?:\.\w+(?:\[[^\]]*\])?)?\s*=(?!=)')
LFS_BITS = re.compile(r'^\t(\w+)\.u32 = REX_LOAD_D_U32\((%s)\.u32, (-?\d+)\);$' % R1)
PURE = re.compile(r'^\t((?:ctx\.|l+_|t_)?f\d+)\.f64 = (rex::ppc::SingleToDoublePure\((\w+)\.u32\));$')
LFS = re.compile(r'^\t((?:ctx\.|l+_|t_)?f\d+)\.f64 = (REX_LOAD_D_F64ANY\((%s)\.u32, (-?\d+)\)|double\(REX_LOAD_D_F32\((%s)\.u32, (-?\d+)\)\));$' % (R1, R1))
LWZ = re.compile(r'^\t((?:ctx\.|l+_|t_)?r\d+l?)\.u64 = (REX_LOAD_D_U32\((%s)\.u32, (-?\d+)\));$' % R1)
WRITE = re.compile(r'STORE|REX_CARD|REX_GUEST_CAS|simde_mm_storeu?_\w+\(\(simde__m128i\*\)REX_|memcpy|memset|REX_MEM')
OWN = re.compile(r'(?:STORE_D_(U8|U16|U32|U64|F32ANY|F64ANY)(?:_C)?|STORE_D_F32)\((?:REX_SD\()?(%s)\.u32\)?, (-?\d+),' % R1)
# Port 789: what is remembered lives only over statements that are known. Everything a line calls has to be one of these, which read, compute or
# prefetch; anything else (a call in whatever spelling, a store this file does not know, stvlx among them) ends all of it.
PURE_CALL = re.compile(r'(?:if|float|double|bool|u?int(?:8|16|32|64)_t|[us](?:8|16|32|64)|std::(?:bit_cast|fma|abs|min|max|isnan|sqrt|fabs|floor)\w*|rex::ppc::(?:SingleToDouble|DoubleToSingle|QuietSingle)\w*|'
                       r'__builtin_(?:bswap|expect|rotate|clz|ctz|prefetch|sqrt|fabs|trunc)\w*|simde_mm_(?!store|stream|maskmove|clflush)\w+|simde_vreinterpret\w+|'
                       r'REX_(?:LOAD_(?!C)|RO_|BSWAP|F(?:MUL|ADD|SUB|MADD|MSUB|NMADD|NMSUB|DIV|SQRT|RES|RSQRTE|CTID|CTIW|SEL)|V[A-Z]|DP_|MAT_|COMPARE_|FLUSH_|STACK_(?:LANE|LANE_PLAIN|WORD|VEC|VEC_EA|VEC_CARD|RANGE)\b|'
                       r'LANE_|SHUFFLE|RAW_ADDR|PF_|SILENT_|CHANGED_|PROMOTED_IS|LOOP_LOCAL|DEAD_)\w*|'
                       r's\.(?:Hit|Stopped|Note)|\w+\.compare(?:<\w+>)?|\w+(?:\.\w+)*\.(?:disable|enable)FlushMode\w*|Hit|Stopped|Note|compare|disableFlushModeUnconditional|disableFlushMode|enableFlushMode\w*)$')
CALLED = re.compile(r'(?<![\w.>])([A-Za-z_][\w:.]*)(?:<[\w:]+>)?\s*\(')
WHOLE = re.compile(r'(?<![\w.])((?:ctx\.|l+_|t_)?v\d+)(?![\w.\[])')       # a vector handed on whole: it may come back with another value
LOCAL_SET = re.compile(r'(?<![\w.])(\w+)(?:\.\w+)?\s*=(?!=)')           # a local that gets a value, in whatever form
SIZE = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32ANY': 4, 'F64ANY': 8, None: 4}
BACK_LANE = re.compile(r'REX_STACK_LANE(?:_PLAIN)?\((?:ctx\.|l+_|t_)?v\d+, \d, (rex::ppc::SingleToDoublePure\(\w+\.u32\)|REX_LOAD_D_F64ANY\([^()]*\)|double\(REX_LOAD_D_F32\([^()]*\)\))\)')
BACK_EA = re.compile(r'REX_STACK_VEC_EA\([^,]+, -?\d+, (\([^()]*\) & ~0xF)\)')
BACK = re.compile(r'REX_STACK_VEC\([^,]+, -?\d+, ea\)')


BACK_WORD = re.compile(r'REX_STACK_WORD\((?:ctx\.|l+_|t_)?v\d+, \d, (REX_LOAD_D_U32\([^()]*\))\)')


def restore(text):
    text = BACK_WORD.sub(r'\1', BACK_LANE.sub(r'\1', text))
    return BACK.sub('REX_RAW_ADDR(ea)', BACK_EA.sub(r'\1', text)).replace('REX_STACK_VEC_CARD(ea)', 'REX_CARD(ea)')


def change(text):
    L = text.split('\n')
    at, value, count = {}, {}, 0      # a register -> its distance from r1; -> its constant
    r1 = None
    for i, l in enumerate(L):
        if l.startswith('\t//') or not l:
            continue
        m = EA.match(l)
        if m:
            by, reg = m.group(2), m.group(3)
            d = value.get(reg) if by else at.get(reg)
            if by and r1 and by != r1:
                d = None
            base = by or r1
            if d is not None and d % 16 == 0 and base and i + 1 < len(L):
                k = i + 1
                while k < len(L) and L[k].startswith('\t//'):
                    k += 1
                if ACCESS.match(L[k]):
                    L[i] = '\tea = REX_STACK_VEC_EA(%s.u32, %d, %s);' % (base, d, m.group(1))
                    L[k] = L[k].replace('REX_RAW_ADDR(ea)', 'REX_STACK_VEC(%s.u32, %d, ea)' % (base, d)).replace('REX_CARD(ea)', 'REX_STACK_VEC_CARD(ea)')
                    count += 1
            continue
        m = SET.match(l)
        if m:
            reg = m.group(1)
            value.pop(reg, None)
            if re.fullmatch(R1, reg):
                at.clear()
            elif r1 is None or r1 == m.group(2):
                r1 = m.group(2)
                at[reg] = int(m.group(3))
            else:
                at.pop(reg, None)
            continue
        m = CONST.match(l)
        if m:
            at.pop(m.group(1), None)
            value[m.group(1)] = int(m.group(2))
            continue
        if STOP.search(l):
            at.clear()
            value.clear()
            r1 = None
            continue
        # a register that may be written here: an assignment to one of its parts, or the register handed on whole
        for n in NAMES.finditer(l):
            rest = l[n.end():]
            if not rest.startswith('.') or re.match(r'\.\w+\s*(?:[-+|&^*/]|<<|>>)?=(?!=)', rest) or re.match(r'\.\w+(?:\+\+|--)', rest):
                if re.fullmatch(R1, n.group(1)):
                    at.clear()
                    r1 = None
                at.pop(n.group(1), None)
                value.pop(n.group(1), None)
    return '\n'.join(L), count


def lanes(text):
    """the floats and words that are read back from a vector just stored, from the vector"""
    L, slots, r1, bits, count = text.split('\n'), {}, None, {}, 0     # a slot's distance from r1 -> the vector whose value it holds
    for i, l in enumerate(L):
        if l.startswith('\t//') or not l:
            continue
        if not slots and not bits and 'REX_STACK_VEC(' not in l:      # (with a local still remembered every line counts: port 789)
            continue
        m = VSTORE.search(l)
        if m:
            base = re.search(r'REX_STACK_VEC\((%s)\.u32' % R1, l).group(1)
            if base != r1:
                slots.clear()
                r1 = base
            d = int(m.group(1))
            slots = {k: v for k, v in slots.items() if not d - 16 < k < d + 16}
            if l.startswith('\tif (') and not re.match(r'\tif \(s\.Note\(', l):      # a store that may not be made
                continue
            slots[d] = m.group(2)
            continue
        if STOP.search(l) and not l.startswith('\tif ('):
            slots.clear()
            bits.clear()
            continue

        def lane(base, d):
            for k, v in slots.items():
                if base == r1 and k <= d < k + 16 and (d - k) % 4 == 0:
                    return '%s, %d' % (v, 3 - (d - k) // 4)

        m = LFS_BITS.match(l)
        if m:
            bits[m.group(1)] = lane(m.group(2), int(m.group(3)))
            continue
        # The same local with bits from anywhere else is not the slot's any more (pgr3-nx, 2026-12-15: `fb0.u32 = REX_RO_CFG_U32(...)`, and the next
        # conversion took a vector stored long before; the car fell through the track).
        for n in LOCAL_SET.findall(l):
            bits.pop(n, None)
        m = PURE.match(l)
        if m:
            if bits.get(m.group(3)):
                L[i] = '\t%s.f64 = REX_STACK_LANE(%s, %s);' % (m.group(1), bits[m.group(3)], m.group(2))
                count += 1
            continue
        m = LFS.match(l)
        if m:
            at = lane(m.group(3) or m.group(5), int(m.group(4) or m.group(6)))
            if at:
                L[i] = '\t%s.f64 = REX_STACK_LANE_PLAIN(%s, %s);' % (m.group(1), at, m.group(2))
                count += 1
            continue
        m = LWZ.match(l)
        if m and not re.fullmatch(R1, m.group(1)):
            at = lane(m.group(3), int(m.group(4)))
            if at:
                L[i] = '\t%s.u64 = REX_STACK_WORD(%s, %s);' % (m.group(1), at, m.group(2))
                count += 1
            continue
        for name in [m.group(1) or m.group(2) for m in VSET.finditer(l)] + WHOLE.findall(l):      # a vector that gets another value, or may
            slots = {k: v for k, v in slots.items() if v != name}
            bits = {k: v for k, v in bits.items() if not v or v.split(',')[0] != name}
        if WRITE.search(l):
            m = OWN.search(l)
            if m and m.group(2) == r1 and len(WRITE.findall(l)) == 1:      # a store of the stack's: only what it covers
                d, z = int(m.group(3)), SIZE[m.group(1)]
                slots = {k: v for k, v in slots.items() if d + z <= k or k + 16 <= d}
            else:
                slots.clear()
        elif not all(PURE_CALL.match(x) or x.startswith('simde_mm_store') for x in CALLED.findall(l)):      # (a simde store that is no WRITE: into a register's own place)
            slots.clear()
            bits.clear()
        if r1 and re.search(r'(?<![\w.])%s(?:\.\w+)?\s*=(?!=)' % re.escape(r1), l):
            slots.clear()
    return '\n'.join(L), count


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')) + glob.glob(os.path.join(a.gen, 'hot', 'n_*.h')))
    if not files:
        sys.exit('ERROR (post-codegen patch): stack_vectors: no generated files in %s' % a.gen)
    total = changed = read = 0
    for path in files:
        old = open(path, encoding='utf-8', newline='').read()
        text = restore(old)
        if not a.restore:
            text, n = change(text)
            total += n
            text, n = lanes(text)
            read += n
        if text != old:
            changed += 1
            open(path, 'w', encoding='utf-8', newline='').write(text)
    for path in glob.glob(os.path.join(a.gen, '*_pch.h')):
        old = open(path, encoding='utf-8', newline='').read()
        text = re.sub(re.escape(MARKER) + r'.*?// end of tools/stack_vectors\.py\n', '', old, flags=re.S)
        if not a.restore:
            text = text.rstrip('\n') + '\n' + MACROS
        if text != old:
            open(path, 'w', encoding='utf-8', newline='').write(text)
    print('stack_vectors: %s (%d files changed)' % ('taken out' if a.restore else '%d vector loads and stores of stack slots by the stack pointer, %d floats and words read from the vector just stored there' % (total, read), changed))


if __name__ == '__main__':
    main()
