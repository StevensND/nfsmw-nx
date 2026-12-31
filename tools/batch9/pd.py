"""Batch 9, agent PD: calls, registers and frames, round two (ideas 5700 to 5799). General, exact text rules on the running forms of the hot copies."""
import glob
import re

rd = lambda p: open(p, encoding='utf-8', newline='').read()


def wr(p, t):
    with open(p, 'w', encoding='utf-8', newline='') as f:
        f.write(t)


HOT = lambda root: sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
HEAD = re.compile(r'^(?:template <class S>\s*)?(?:BANJO_HOT_ROOT_SPEC |\[\[[^\]]*\]\] )*static (?:inline )?void f_sub_[0-9A-F]{8}\(.*\{\s*$')


def bodies(L):
    """(first line behind the head, line of the closing brace) of every running form"""
    a = None
    for i, l in enumerate(L):
        if a is None:
            if 'f_sub_' in l and HEAD.match(l):
                a = i + 1
        elif l.startswith('}'):
            yield a, i
            a = None


# ---- 5710
V = r'(?:ctx\.|l_|ll_|m_)?v\d+'
VREG = re.compile(r'(?<![\w.])%s(?=\.|\b)' % V)
VREAD = re.compile(r'simde_mm_load_(?:ps|si128)\((?:\(simde__m128i\*\))?%s\.\w+\)' % V)
DOT = re.compile(r'^\s*simde_mm_store_ps\((%s)\.f32, REX_DP_SUM\((rex_dp\d+) = REX_DP_PRODUCTS\(simde_mm_load_ps\((%s)\.f32\), simde_mm_load_ps\((%s)\.f32\), 0xFF\)\)\);\s*$' % (V, V, V))
ZIP = re.compile(r'^(\s*)simde_mm_store_si128\(\(simde__m128i\*\)(%s)\.u32, simde_mm_unpack(hi|lo)_epi32\(simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u32\), '
                 r'simde_mm_load_si128\(\(simde__m128i\*\)(%s)\.u32\)\)\);\s*$' % (V, V, V))
# what ends a straight stretch: labels, braces at a line's start, calls, setjmp (asm statements name general registers only, but what they are for is not looked at)
CUT = re.compile(r'^\s*(?:[A-Za-z_]\w*\s*:(?!:)|case\b|default\b|switch\b|while\b|for\b|do\b|else\b|\}|\{|#)|\bsub_[0-9A-Fa-f]{8}\b|__imp__|REX_CALL|REX_INL|REX_LEAF|REX_TINY|Native\(|setjmp|'
                 r'longjmp|asm\b|\bf_|\bo_|\breturn;|goto\b|\{\s*$')
DECLARED = re.compile(r'^\s*simde__m128 rex_\w+(?:, rex_\w+)*;\s*$')
STOPPED = re.compile(r'^\s*if \(s\.(?:Stopped|Open)\(\)\) return;\s*$')
MODE = re.compile(r'fpscr\.|REX_FLUSH')
MODE_SAME = ('REX_FLUSH_KNOWN_ON();', 'REX_FLUSH_HOIST_KNOWN_ON();')        # statements that say the mode and change nothing


def quad_row(d):
    """(swapped, B, [R0 .. R3]) where the four dot products d[0] .. d[3] are lanes 0 .. 3 of the row B times a matrix (tools/dot_merge.py's row_of)"""
    for side in (0, 1):
        common = d[0]['ops'][side]
        if any(x['ops'][side] != common for x in d) or len({v for v, _ in common}) != 1 or [k for _, k in common] != [0, 1, 2, 3]:
            continue
        rows = []
        for j in range(4):
            col = [x['ops'][1 - side][j] for x in d]
            if len({v for v, _ in col}) != 1 or [k for _, k in col] != [0, 1, 2, 3]:
                break
            rows.append(col[0][0])
        if len(rows) == 4:
            return side == 1, common[0][0], rows
    return None


def rows_before_the_mode_changes(L, a, b):
    n = 0
    new, behind, decl = {}, {}, []      # line -> its new text; line -> statements behind it
    state, lanes, start, phase, touched, lone = {}, {}, a - 1, 0, {}, False
    text = '\n'.join(l for l in L[a:b] if not DECLARED.match(l))
    if 'REX_DP_SUM(' not in text or 'unpack' not in text:
        return 0

    def get(r):
        if r not in lanes:
            lanes[r] = tuple(((start, r), k) for k in range(4))
        return lanes[r]

    def write(r, x):
        state.pop(r, None)
        lanes[r] = tuple(((x, r), k) for k in range(4))

    kept = {}
    whole = lambda x: x == a - 1 or L[x].split('//')[0].rstrip()[-1:] in (';', '{', '}', ':') or L[x].startswith('#')     # a statement may stand behind line x

    def capture(v):
        if v not in kept:
            kept[v] = 'rex_ov%d' % len(kept)
            behind.setdefault(v[0], []).insert(0, '\t%s = simde_mm_load_ps(%s.f32);' % (kept[v], v[1]))
        return kept[v]

    for x in range(a, b):
        l = L[x].split('//')[0].rstrip()
        s = l.strip()
        if not s or STOPPED.match(l):
            continue
        for r in VREG.findall(l):
            touched.setdefault(r, []).append(x)
        m = DOT.match(l) if not lone else None
        if m:
            r, t, p, q = m.groups()
            d = {'line': x, 'reg': r, 'name': t, 'ops': (get(p), get(q)), 'phase': phase}
            write(r, x)
            state[r] = (d,)
            continue
        m = ZIP.match(l) if not lone else None
        if m:
            ind, d, hl, p, q = m.groups()
            u, w = state.get(p), state.get(q)
            lp, lq, k = get(p), get(q), 2 if hl == 'hi' else 0
            state.pop(d, None)
            lanes[d] = (lp[k], lq[k], lp[k + 1], lq[k + 1])
            if u and w:
                if len(u) == len(w) == 1:
                    state[d] = (u[0], w[0])
                    continue
                u, w = (u * 2)[:2], (w * 2)[:2]
                dots = (u[0], w[0], u[1], w[1])
                row = quad_row(dots) if len({z['line'] for z in dots}) == 4 and len({z['phase'] for z in dots}) == 1 and dots[0]['phase'] != phase else None
                if row and all(whole(v[0]) for v in [row[1]] + row[2]):
                    at = max(z['line'] for z in dots)
                    # the sums become lanes of the row where nothing reads or writes them, or uses their products, before the row is there
                    free = all(z['line'] not in new and not [y for y in touched[z['reg']] if z['line'] < y <= at] and len(re.findall(r'\b%s\b' % z['name'], text)) == 1 for z in dots) and \
                        len({z['reg'] for z in dots}) == 4
                    if free:
                        o = 'rex_ow%d' % n
                        n += 1
                        decl.append(o)
                        val = 'REX_MAT_ROW%d(%s, %s)' % (2 if row[0] else 1, capture(row[1]), ', '.join(capture(v) for v in row[2]))
                        out = ['\t%s = %s;  // 5710' % (o, val)]
                        for i, z in sorted(enumerate(dots), key=lambda y: y[1]['line']):
                            new[z['line']] = '\t;  // 5710: a lane of the row below'
                            out.append('\tsimde_mm_store_ps(%s.f32, simde_mm_permute_ps(%s, 0x%02X));' % (z['reg'], o, i * 0x55))
                        behind.setdefault(at, []).extend(out)
                        new[x] = '%ssimde_mm_store_ps(%s.f32, %s);  // 5710, was: %s' % (ind, d, o, s)
                        write(d, x)
            continue
        if CUT.search(l) or s.endswith(')') or lone:       # (`if (..)` with its statement on the next line: that one is cut off too)
            lone = s.endswith(')')
            state.clear()
            lanes.clear()
            start = x
            phase += 1
            continue
        if MODE.search(l) and s not in MODE_SAME:
            phase += 1
        for r in set(VREG.findall(VREAD.sub('', l))):
            write(r, x)
    if not n:
        return 0
    for x in range(a, b):
        if x in new:
            L[x] = new[x]
        if x in behind:
            L[x] += '\n' + '\n'.join(behind[x])
    L[a - 1] += '\n\tsimde__m128 ' + ', '.join(decl + list(kept.values())) + ';' + ''.join('\n' + t for t in behind.get(a - 1, []))
    return n


def i5710_matrix_row_before_the_mode_changes(root):
    """A row times a matrix by four dot products whose merges (vmrghw) stand behind a change of the float mode: tools/dot_merge.py lets go of the dots there, for its adds run at the merge. The row is made where the last
    dot stands, in the dots' own mode; the four sums are its lanes. The matrix's transposed form is wanted no more: four vectors less alive over the loop. Same products and sums (rex/ppc/vec_matrix.h)."""
    n = f = 0
    for p in HOT(root):
        s = rd(p)
        if 'REX_DP_SUM(' not in s:
            continue
        L = s.split('\n')
        k = sum(rows_before_the_mode_changes(L, a, b) for a, b in list(bodies(L)))
        if k:
            wr(p, '\n'.join(L))
            n += k
            f += 1
    print('i5710_matrix_row_before_the_mode_changes: %d places in %d files' % (n, f))


IDEAS = {'i5710_matrix_row_before_the_mode_changes': i5710_matrix_row_before_the_mode_changes}
