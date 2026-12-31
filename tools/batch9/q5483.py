"""tools/codegen_batch9.py: i5483b, i5484, i5485 (batch 10, agent CB, 2026-12-28); HOT and IDEAS come from the runner. i5483b runs behind 5399 (or without it)."""
import re
def rd(p):
    with open(p, encoding='utf-8', newline='') as f: return f.read()
def wr(p, t):
    with open(p, 'w', encoding='utf-8', newline='') as f: f.write(t)
def idea(f): IDEAS[f.__name__] = f; return f
# ---- 5483
MAC83 = r'''
#if defined(REX_CARD_ASM2) && !defined(REX_CARD_NONE_)  // batch 10, idea 5483: `rex_card_run` holds 0 where no card is waiting; GCC knows it at many of its places once the member is written out, but an asm looks at page 0 all the same
#define REX_CARD_NONE_(x) (__builtin_strstr(#x, "rex_card_run") != 0 && __builtin_constant_p((u32)(x) == 0u) && (u32)(x) == 0u)
#undef REX_CARD
#undef REX_CARDS2
#undef REX_CARDS3
#undef REX_CARDS4
#define REX_CARD(ea) ({ if (!REX_CARD_NONE_(ea)) REX_CARD_ASM1(ea); (void)0; })
#define REX_CARDS2(a, b) do { if (REX_CARD_NONE_(b)) REX_CARD(a); else if (REX_CARD_NONE_(a)) REX_CARD(b); else REX_CARD_ASM2(a, b); } while (0)
#if defined(REX_CARD_ASM3)  // (5399: a group's looks in one asm)
#define REX_CARDS3_ALL_(a, b, c) REX_CARD_ASM3(a, b, c)
#define REX_CARDS4_ALL_(a, b, c, d) REX_CARD_ASM4(a, b, c, d)
#else
#define REX_CARDS3_ALL_(a, b, c) do { REX_CARD_ASM2(a, b); REX_CARD(c); } while (0)
#define REX_CARDS4_ALL_(a, b, c, d) do { REX_CARD_ASM2(a, b); REX_CARD_ASM2(c, d); } while (0)
#endif
#define REX_CARDS3(a, b, c) do { if (REX_CARD_NONE_(c)) REX_CARDS2(a, b); else if (REX_CARD_NONE_(b)) REX_CARDS2(a, c); else if (REX_CARD_NONE_(a)) REX_CARDS2(b, c); else REX_CARDS3_ALL_(a, b, c); } while (0)
#define REX_CARDS4(a, b, c, d) do { if (REX_CARD_NONE_(d)) REX_CARDS3(a, b, c); else if (REX_CARD_NONE_(c)) REX_CARDS3(a, b, d); else if (REX_CARD_NONE_(b)) REX_CARDS3(a, c, d); else if (REX_CARD_NONE_(a)) REX_CARDS3(b, c, d); else REX_CARDS4_ALL_(a, b, c, d); } while (0)
#endif
'''
@idea
def i5483b_no_look_at_page_zero(root):
    """820 hands an inlined member the card that waits in `rex_card_run`, 0 where none does. Its macros left a card out whose address GCC knows to be 0; since the looks are written as an asm (REX_CARD_ASM1 / 2) that is lost: `mov w6, 0; lsr
    w17, w6, 12; ldrb; orr` in front of the branch, 1 look in 40 of the hub's. The asm forms (5399's of three and four too: run behind it) ask again, only where the place names rex_card_run. Exact: page 0 of the guest has no memory and no mark, its byte is 0 for ever."""
    N = 'i5483b_no_look_at_page_zero'; q = root + '/app/generated/renut_pch.h'; s = rd(q); n = 0
    a = max(s.find('#define REX_CARDS4(a, b, c, d) do { REX_CARD_ASM2(a, b); REX_CARD_ASM2(c, d); } while (0)'), s.find('#define REX_CARDS4(a, b, c, d) REX_CARD_ASM4(a, b, c, d)')); b = s.find('#endif', a)
    if a >= 0 and 'REX_CARD_NONE_(x)' not in s:
        nl = '\r\n' if '\r\n' in s[:3000] else '\n'; e = s.index('\n', b) + 1; wr(q, s[:e] + MAC83.lstrip('\n').replace('\n', nl) + s[e:])
        for p in HOT(root): n += len(re.findall(r'\bREX_CARDS?\d?\([^;\n]*\brex_card_run\b', rd(p)))
    print('%s: %d places' % (N, n))
# ---- 5484
MAC84 = r'''
#if defined(__SWITCH__) && defined(__aarch64__) && defined(REX_STACK_LANES_IN_REGISTER) && !defined(REX_LANE_OF_VECTOR)  // batch 10, idea 5484: a word of a vector register taken out of the whole vector
#define REX_LANE_OF_VECTOR 1
#define REX_LANE_F32_(v, n) vgetq_lane_f32(vld1q_f32((v).f32), (n))
#define REX_LANE_U32_(v, n) vgetq_lane_u32(vld1q_u32((v).u32), (n))
#undef REX_STACK_LANE
#undef REX_STACK_LANE_PLAIN
#undef REX_STACK_WORD
#define REX_STACK_LANE(v, n, old) (RexSingleToDoubleSharedF(REX_LANE_F32_(v, n)))
#define REX_STACK_LANE_PLAIN(v, n, old) (double(REX_LANE_F32_(v, n)))
#define REX_STACK_WORD(v, n, old) (REX_LANE_U32_(v, n))
#undef REX_STACK_LANE_PLAIN_R
#define REX_STACK_LANE_PLAIN_R(v, n, old) (double(REX_LANE_F32_(v, n)))
#endif
'''
@idea
def i5484_lane_out_of_the_whole_vector(root):
    """Batch 7 and 8 read a word of a vector that was just stored in the frame out of the register (REX_STACK_LANE: `(v).f32[2]`). To GCC that is a four-byte read of the register's sixteen bytes of memory: it keeps the vector in the frame,
    stores it whole and loads the half it wants into an integer register (`str q31, [sp, 160]`, `ldr x4, [sp, 168]`, `sxtw x4, w4`, `fmov d17, x4`), a load that waits for the store and two moves between the register files. Taken out of the
    whole vector (vgetq_lane) it is `mov s17, v31.s[2]`. Exact: the same four bytes, moved without a float operation."""
    N = 'i5484_lane_out_of_the_whole_vector'; q = root + '/app/generated/renut_pch.h'; s = rd(q); n = 0
    a = s.rfind('#define REX_STACK_WORD_R(v, n, old)'); b = s.find('#endif', a)
    if a >= 0 and 'REX_LANE_OF_VECTOR' not in s:
        nl = '\r\n' if '\r\n' in s[:3000] else '\n'; e = s.index('\n', b) + 1; wr(q, s[:e] + MAC84.lstrip('\n').replace('\n', nl) + s[e:])
        for p in HOT(root): n += len(re.findall(r'\bREX_STACK_(?:LANE|WORD)\w*\(', rd(p)))
    print('%s: %d places' % (N, n))
# ---- 5485
MAC85 = r'''
#if defined(__GNUC__) && defined(__aarch64__) && !defined(_WIN32)  // batch 10, idea 5485: a permuted vector as it is from here on: GCC does not merge the next shuffle into this one (a table look-up in two registers)
#define REX_SHUF_DONE(x) ({ auto rex_sd_ = (x); __asm__("" : "+w"(rex_sd_)); rex_sd_; })
#else
#define REX_SHUF_DONE(x) (x)
#endif
'''
_S85 = re.compile(r'^\s*simde_mm_store_(?:ps|si128)\((?:\(simde__m128i\*\))?((?:ctx\.)?\w+)\.(?:f32|u32|u8|s32), (.*)\);\s*$')
_A85 = re.compile(r'^simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?((?:ctx\.)?\w+)\.(?:f32|u32|u8|s32)\)$')
def _args85(s):
    d = 0; o = ['']
    for c in s:
        if c == ',' and not d: o.append(''); continue
        d += (c in '([{') - (c in ')]}'); o[-1] += c
    return [x.strip() for x in o]
def _perm85(e):
    """(source names, four of (which source, lane)) of a constant word permute, else None"""
    m = re.match(r'^(\w+)\((.*)\)$', e)
    if not m: return None
    f, a = m[1], _args85(m[2]); V = lambda x: (lambda q: q[1] if q else None)(_A85.match(x)); I = lambda x: int(x, 0) if re.fullmatch(r'0x[0-9A-Fa-f]+|\d+', x) else None
    if _A85.match(e): return (V(e),), [(0, i) for i in range(4)]
    if f in ('simde_mm_shuffle_epi32', 'simde_mm_permute_ps') and len(a) == 2 and V(a[0]) and I(a[1]) is not None: return (V(a[0]),), [(0, I(a[1]) >> 2 * i & 3) for i in range(4)]
    k = re.fullmatch(r'REX_SHUF_(\d+)_', f)
    if k and len(a) == 1 and V(a[0]): return (V(a[0]),), [(0, int(k[1]) >> 2 * i & 3) for i in range(4)]
    if f in ('simde_mm_unpacklo_epi32', 'simde_mm_unpackhi_epi32') and len(a) == 2 and V(a[0]) and V(a[1]):
        h = 2 * (f == 'simde_mm_unpackhi_epi32'); return (V(a[0]), V(a[1])), [(0, h), (1, h), (0, h + 1), (1, h + 1)]
    if f == 'simde_mm_alignr_epi8' and len(a) == 3 and V(a[0]) and V(a[1]) and I(a[2]) in (4, 8, 12): return (V(a[0]), V(a[1])), [(1, k) if k < 4 else (0, k - 4) for k in range(I(a[2]) // 4, I(a[2]) // 4 + 4)]
    if f == 'simde_mm_blend_ps' and len(a) == 3 and V(a[0]) and I(a[2]) is not None:
        q = _perm85(a[1])
        if q and len(q[0]) == 1: return (V(a[0]), q[0][0]), [(1, q[1][i][1]) if I(a[2]) >> i & 1 else (0, i) for i in range(4)]
    if f == 'REX_BLEND2' and len(a) == 8 and V(a[0]) and V(a[1]) and I(a[2]) is not None and I(a[3]) is not None: return (V(a[0]), V(a[1])), [(1, I(a[2]) >> 2 * i & 3) if I(a[3]) >> i & 1 else (0, i) for i in range(4)]
    return None
def _one85(p):
    """does one instruction make these four lanes (0..7, two registers)? zip, uzp, trn, ext, dup, ins, rev64, of words or doublewords"""
    P = []
    for q in (p, [x ^ 4 for x in p]):
        P += [q == r for r in ([0, 4, 1, 5], [2, 6, 3, 7], [0, 2, 4, 6], [1, 3, 5, 7], [0, 4, 2, 6], [1, 5, 3, 7], [0, 1, 4, 5], [2, 3, 6, 7], [0, 1, 6, 7], [2, 3, 4, 5])]
        P += [q == list(range(k, k + 4)) for k in range(5)]
        P.append(sum(q[i] != i for i in range(4)) <= 1)
    return any(P)
@idea
def i5485_shuffle_of_a_shuffle_kept_apart(root):
    """GCC melts two word shuffles in a row (a merge of two vectors, then a splat of half of it) into one permute of the two first vectors. Where no instruction makes that permute it is a table look-up in a pair of neighbouring registers: the
    two vectors are stored side by side in the frame and loaded as a pair, the table comes from the constants (stp q, ldp q, adrp, ldr q, tbl). The value between the two is closed (an empty asm behind the first shuffle) where a reader in the
    same stretch would need such a table: two instructions between registers. Exact: lanes move, no value is computed."""
    N = 'i5485_shuffle_of_a_shuffle_kept_apart'; n = 0
    for p in HOT(root):
        s = rd(p)
        if 'simde_mm_unpack' not in s and 'simde_mm_blend' not in s and 'simde_mm_alignr' not in s: continue
        nl = '\r\n' if '\r\n' in s[:3000] else '\n'; L = s.split(nl); val = {}; D = {}; cut = set(); nx = 0
        def of(v):
            nonlocal nx
            if v not in val: nx += 1; val[v] = nx
            return val[v]
        for i, l in enumerate(L):
            t = l.strip()
            if re.match(r'(?:loc_\w+:|goto |return|\}|case |default:)', t): val = {}; D = {}; continue
            m = _S85.match(l); w = _args85(m[2]) if m else None
            if m and len(w) == 1:
                q = _perm85(m[2])
                if q:
                    S = [of(x) for x in q[0]]; src = [(S[a], b) for a, b in q[1]]
                    if _A85.match(m[2]): val[m[1]] = S[0]; continue
                    for v in set(S):  # is one of the sources itself a shuffle that GCC would melt into this one?
                        if v not in D: continue
                        c = [D[v][1][b] if a == v else (a, b) for a, b in src]; R = sorted({a for a, b in c})
                        if len(R) == 2 and not _one85([4 * R.index(a) + b for a, b in c]): cut.add(D[v][0])
                    nx += 1; val[m[1]] = nx; D[nx] = (i, src); continue
            for v in set(re.findall(r'\b(?:ctx\.)?(?:\w+_)?v\d+\b|\bvTemp\b|\btemp\b', l)):
                if m and v != m[1]: continue
                nx += 1; val[v] = nx
        for i in cut:
            m = _S85.match(L[i]); a = L[i].index(', ', L[i].index('store_')) + 2; b = L[i].rindex(');'); L[i] = L[i][:a] + 'REX_SHUF_DONE(' + L[i][a:b] + ')' + L[i][b:]; n += 1
        if cut: wr(p, nl.join(L))
    if n:
        q = root + '/app/generated/renut_pch.h'; s = rd(q)
        if 'REX_SHUF_DONE' not in s:
            nl = '\r\n' if '\r\n' in s[:3000] else '\n'; k = s.index('#define REX_STACK_WORD_R(v, n, old)'); e = s.index('\n', s.index('#endif', s.rindex('#define REX_STACK_WORD_R(v, n, old)'))) + 1; wr(q, s[:e] + MAC85.lstrip('\n').replace('\n', nl) + s[e:])
    print('%s: %d places' % (N, n))
