"""Batch 11, agent CC: the turns of a counted copy loop that were written out (2311) go in blocks, and bytes the function has just stored one by one are put together in a register, not loaded back (5567); a copy loop of
words with its count in ctr goes in blocks (5568); the bytes of an element are turned at once (5569); bytes and halfwords inside eight bytes of one object are read at once (5570)"""
import re, glob
IDEAS = {}
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
def _files(root): return sorted(glob.glob(root + '/app/generated/hot/n_*.h'))
_R = r'(?:ctx\.|l_|ll_|m_|t_|x_|y_)?r\d+_?'
_AD = r'(?:REX_RQ[A-Z]*\((%s)\)|(%s)\.u32)' % (_R, _R)
_LOAD = re.compile(r'\t(%s)\.u64 = (REX_VALUE_LOAD\()?REX_LOAD_(?:I_|D_)?U(8|16|32|64)\(%s(?:, 0)?\)(?(2)\));\Z' % (_R, _AD))
_STORE = re.compile(r'\t(\{ )?BANJO_HOT_STORE_(?:D_)?U(8|16|32|64)(_C)?\(%s(?:, 0)?, (%s)\.u\2\);(?(1) (?:REX_CARD\((%s)\.u(?:64|32)\); )?\})\Z' % (_AD, _R, _R))
_STEP = re.compile(r'\t(%s)\.[us]64 = (?:(REX_ONE_SUM|REX_LOW_)\()?(%s)\.[us]64 \+ (-?\d+)(?(2)\));(?: __asm__\("" : "\+r"\(\1\.u64\)\);)?\Z' % (_R, _R))
_CARD = re.compile(r'\tREX_CARD\((%s)\.u(?:64|32)(?: \+ \(uint64_t\)\(int64_t\)\((-?\d+)\))?\);\Z' % _R)
_CARDS = re.compile(r'\t(?:REX_CARDS?[2-4]?\([^;{}]*\)|rex_c\w+ = [^;{}()]*);\Z')
_MOVE = re.compile(r'\t(?:ctx\.r\d+|l_r\d+|ll_r\d+|x_r\d+_|y_r\d+_)(?:\.u64)? = %s(?:\.u64)?;\Z' % _R)
_TURN = re.compile(r'loc_\w+:;  // idea 2311, turn \d+\Z')
_NOTE = re.compile(r'\s*//[^\n]*\Z')
_calm = lambda t: not t.strip() or t.strip() == ';' or t.strip().startswith('//')
def _strip(l): return l if l.startswith('loc_') else _NOTE.sub('', l.rstrip('\r')) if '//' in l else l.rstrip('\r')
names = lambda t: set(re.findall(r'(?<![\w.])%s(?!\w)' % _R, t))
def _same(d, S):
    """does S name register d, or may one of its names be d's other one (`PPCRegister& l_r9 = ctx.r9;`)?"""
    b = lambda x: x.rstrip('_').split('.')[-1].split('_')[-1]
    return any(x == d or b(x) == b(d) and x.startswith('ctx.') != d.startswith('ctx.') for x in S)
_apart = lambda *N: not any(_same(x, N[i + 1:]) for i, x in enumerate(N))

def _parts(total, big):
    """0 .. total in pieces of BIG bytes and smaller, upwards"""
    P = []; x = 0
    while x < total: z = next(z for z in (16, 8, 4, 2, 1) if z <= big and x + z <= total); P.append((x, z)); x += z
    return P

# ---- the run of turns
def _run(L, i, jumped):
    """L[i] is a load: (behind the last line, S, D, r, bytes a turn, turns, steps, count, wrapped, hits, calm lines, own cards, value load) of the longest run of whole turns from here on, or None"""
    m = _LOAD.match(_strip(L[i]))
    r, S, z = m[1], m[4] or m[5], int(m[3]) // 8; D = None; k = i; at = {S: 0}; wrap = {}; n = 0; cnt = 0; card = False; extra = []; best = None; loaded = False; value = bool(m[2]); ctr = None
    if r == S: return None
    while k < len(L):
        t = _strip(L[k])
        m = _LOAD.match(t)
        if m:
            if loaded or m[1] != r or (m[4] or m[5]) != S or int(m[3]) // 8 != z or at[S] != n * z or bool(m[2]) != value: break
            if n: best = (k, n, dict(at), cnt, dict(wrap), card, list(extra))
            loaded = True; k += 1; continue
        m = _STORE.match(t)
        if m:
            d = m[4] or m[5]
            if not loaded or m[6] != r or int(m[2]) // 8 != z or d in (S, r) or D not in (None, d) or (m[7] and m[7] != d): break
            D = d; at.setdefault(D, 0)
            if at[D] != n * z: break
            card |= bool(m[3] or m[7]); n += 1; loaded = False; k += 1; continue
        m = _STEP.match(t)
        if m and m[1] == m[3] and m[1] != r and (m[1] == S or D is None or m[1] == D) and not (m[1] != S and D is None and n):
            if wrap.get(m[1]) == 'REX_LOW_' and m[2] != 'REX_LOW_': break        # (the high half goes, then the sum goes on: no run has this)
            if m[1] != S and D is None: break                                     # (a step in front of the first store: whose register it is nobody knows yet)
            at[m[1]] = at.get(m[1], 0) + int(m[4]); wrap[m[1]] = m[2]; k += 1; continue
        m = re.match(r'\t--((?:\w+\.)?ctr)\.u64;\Z', t)
        if m and ctr in (None, m[1]): ctr = m[1]; cnt += 1; k += 1; continue
        m = _CARD.match(t)
        if m and m[1] == D:
            if n == 0 or at[D] + int(m[2] or 0) != (n - 1) * z: break
            card = True; k += 1; continue
        if _calm(t) or t == '\tif (s.Stopped()) return;': k += 1; continue
        if re.match(r'\ts\.Hit\(\d+\);\Z', t): extra.append(t); k += 1; continue
        if _TURN.match(t) and t.split(':')[0] not in jumped: k += 1; continue
        if (_CARDS.match(t) or _MOVE.match(t)) and not names(t) & {S, D, r}: extra.append(t); k += 1; continue
        break
    if n and not loaded: best = (k, n, dict(at), cnt, dict(wrap), card, list(extra))
    if not best or D is None or not _apart(S, D, r) or any(_same(x, (S, D, r)) for t in best[6] for x in names(t)): return None
    return dict(end=best[0], S=S, D=D, r=r, z=z, n=best[1], at=best[2], cnt=best[3], ctr=ctr, wrap=best[4], card=best[5], extra=best[6], value=value)

# ---- what the function has stored in its own frame just before
_FST = re.compile(r'\tBANJO_HOT_STORE_D_U(8|16|32|64)(?:_C)?\(REX_R(?:Q[A-Z]*|1[A-Z]*)\(((?:l_|m_|ctx\.)?r1)(?:\.u32)?\), (-?\d+), ([\w.]+|-?\d+)\);\Z')
_FS2 = re.compile(r'\tREX_STORE_RUN2\(u(8|16|32), U\d+, U\1, ((?:l_|m_|ctx\.)?r1)\.u32, (-?\d+), ([\w.]+), ([\w.]+)\);\Z')
_PLAIN = re.compile(r'\t(?:(%s|f\d+|l_f\d+|temp|ctr|ea)(?:\.\w+)? = [^;{}]*;|cr\d\.compare<\w+>\([^;{}]*\);|REX_PF_\w+\([^;{}]*\);|s\.Hit\(\d+\);|REX_FORGET\(\);|REX_CARDS?[2-4]?\([^;{}]*\);)\Z' % _R)
_HARD = re.compile(r'STORE|_sub_|CALL|BARRIER|SYNC|GUEST|asm|fence|INTERLOCKED|DCB|DCBZ|__imp|REX_MM|LOADV|ctx\.')
def _stretch(L, i, S, D, jumped):
    """backwards from line I: (first line of the straight stretch, {S: (frame register, offset)}, the frame's stores [(line, frame register, offset, bytes, value)])"""
    known = {}; closed = set(); st = []; k = i
    while k > 0:
        t = _strip(L[k - 1])
        if _calm(t) or t == '\tif (s.Stopped()) return;': k -= 1; continue
        m = re.match(r'(loc_\w+):', t)
        if m:
            if m[1] in jumped: break
            k -= 1; continue
        m = _FST.match(t)
        if m: st.append((k - 1, m[2], int(m[3]), int(m[1]) // 8, m[4])); k -= 1; continue
        m = _FS2.match(t)
        if m: w = int(m[1]) // 8; st += [(k - 1, m[2], int(m[3]) + w, w, m[5]), (k - 1, m[2], int(m[3]), w, m[4])]; k -= 1; continue
        if not _PLAIN.match(t) or _HARD.search(t): break
        w = re.match(r'\t(%s)(?:\.\w+)? = ' % _R, t)
        if w:
            if re.fullmatch(r'(?:l_|m_|ctx\.)?r1', w[1]): break
            for q in (S, D):
                if w[1] == q and q not in closed:
                    closed.add(q); a = re.match(r'\t%s\.[us]64 = (?:REX_ONE_SUM\()?((?:l_|m_)?r1)\.[us]64 \+ (\d+)\)?;\Z' % re.escape(q), t)
                    if a: known[q] = (a[1], int(a[2]))
        k -= 1
    return k, known, st[::-1]

_PCH67 = r'''
// batch 11, ideas 5567 and 5568: a copy loop in blocks. The target does not begin in the source's first n bytes, asked of the offset in a page (the guest's mirrors of one physical page count as one place)
#define REX_COPY_APART(d, s, n) (((uint32_t)((uintptr_t)(d) - (uintptr_t)(s)) & 0xFFFu) >= (n))
// the turns as they were: each element stored before the next is loaded
#define REX_COPY_UP(T, d, s, n) do { uint8_t* rex_ud_ = (uint8_t*)(d); const uint8_t* rex_us_ = (const uint8_t*)(s); \
    for (uint32_t rex_ui_ = 0; rex_ui_ != (n) * (uint32_t)sizeof(T); rex_ui_ += (uint32_t)sizeof(T)) { T rex_uw_; __builtin_memcpy(&rex_uw_, rex_us_ + rex_ui_, sizeof(T)); __asm__("" : "+r"(rex_uw_)); \
      __builtin_memcpy(rex_ud_ + rex_ui_, &rex_uw_, sizeof(T)); } } while (0)
'''
_T = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}
def _again(S, by, w): return '\t%s.u64 = %s;' % (S, '%s(%s.s64 + %d)' % (w, S, by) if w else '%s.s64 + %d' % (S, by))
def _file67(s, serial):
    if 'idea 2311, turn' not in s: return s, 0, 0, serial
    L = s.split('\n'); jumped = set(); n = held = 0; i = -1; rare = False; nl = '\r' if s.endswith('\r\n') or L[0].endswith('\r') else ''
    while i + 1 < len(L):
        i += 1
        if 'PPCContext' in L[i] and L[i].rstrip().endswith('{'):
            h = re.match(r'(?:.*\b)?static .*?\b([fo])_sub_\w+\(PPCContext', L[i]); rare = bool(h) and h[1] == 'o'
            body = []        # (the labels this function jumps to: another one of the file may have labels of the same names)
            for k in range(i, len(L)):
                body.append(L[k])
                if L[k].startswith('}'): break
            body = '\n'.join(body); jumped = set(re.findall(r'\bgoto (loc_\w+)', body)) | set(re.findall(r'&&(loc_\w+)', body)) | set(re.findall(r'\bREX_\w*GOTO\w*\([^;]*?(loc_\w+)', body))
        if rare or not _LOAD.match(_strip(L[i])): continue
        q = _run(L, i, jumped)
        if not q: continue
        S, D, r, z, N, at = q['S'], q['D'], q['r'], q['z'], q['n'], q['at']; total = N * z
        if total < 16 or N < 3 or not any(_TURN.match(_strip(l)) for l in L[i:q['end']]): continue
        first, known, st = _stretch(L, i, S, D, jumped)
        P = _parts(total, 8); own = known.get(S); same = own and D in known and known[D][0] == own[0]; gap = known[D][1] - own[1] if same else None
        if own: st = st[max([k + 1 for k, q_ in enumerate(st) if q_[1] != own[0]], default=0):]      # (a store by another name of the stack pointer: what lies behind it counts)
        shadow = {}
        if own and not (same and abs(gap) < total):
            for x, w in P:
                if w < 4: continue
                lo = own[1] + x; got = [q_ for q_ in st if q_[1] == own[0] and q_[2] < lo + w and lo < q_[2] + q_[3]]
                if got and all(lo <= q_[2] and q_[2] + q_[3] <= lo + w for q_ in got): shadow[x] = got
        if same and gap is not None and 0 < gap < 32: continue            # (the places lie over each other)
        o = []; pre = {}
        for x, got in shadow.items():
            w = {p[0]: p[1] for p in P}[x]; v = 'rex_h%d_' % (serial + len(pre)); pre[x] = v
        serial += len(pre)
        name = lambda x: pre.get(x) or 'rex_u%d_' % x
        body = []; ind = []
        for k in range(0, len(P), 4):
            for x, w in P[k:k + 4]:
                if x not in shadow: body.append('\tconst %s rex_u%d_ = REX_LOAD_D_U%d(REX_RQ(%s), %d);' % (_T[w], x, 8 * w, S, x))
            for x, w in P[k:k + 4]: body.append('\tBANJO_HOT_STORE_D_U%d(REX_RQ(%s), %d, %s);' % (8 * w, D, x, name(x)))
        x, w = P[-1]; last = '(%s)%s' % (_T[z], name(x)) if w >= z else None
        if last is None: continue
        body.append('\t%s.u64 = %s;' % (r, 'REX_VALUE_LOAD(%s)' % last if q['value'] else last))
        cards = ['\tREX_CARD((u32)(%s.u32) + (u32)(%d));' % (D, y) for y in ((0, total - z) if total > z else (0,))] if q['card'] else []
        tail = [_again(R, at[R], q['wrap'].get(R)) for R in (S, D) if at.get(R)] + (['\t%s.u64 -= %d;' % (q['ctr'], q['cnt'])] if q['cnt'] else [])
        far = max(32, total) if shadow else 32
        if gap is None:
            o.append('\t{ if (REX_COPY_APART(REX_ADDR_D(REX_RQ(%s), 0), REX_ADDR_D(REX_RQ(%s), 0), %du)) [[likely]] {  // batch 11, idea 5567: %d turns' % (D, S, far, N)); o += body
            o.append('\t} else {'); o.append('\t{ if (s.Note((u32)(%s.u32), %d)) REX_COPY_UP(%s, REX_ADDR_D(REX_RQ(%s), 0), REX_ADDR_D(REX_RQ(%s), 0), %du); }' % (D, total, _T[z], D, S, N))
            e = 'REX_LOAD_D_U%d(REX_RQ(%s), %d)' % (8 * z, S, total - z)
            # what the last turn loaded lies in the target now (a store of the same turn cannot change it, one before it can)
            e = 'REX_LOAD_D_U%d(REX_RQ(%s), %d)' % (8 * z, D, total - z)
            o.append('\t%s.u64 = %s;' % (r, 'REX_VALUE_LOAD(%s)' % e if q['value'] else e)); o.append('\t} }')
        else: o.append('\t{  // batch 11, idea 5567: %d turns, from one place of the frame to another' % N); o += body; o.append('\t}')
        # (a page is marked behind the store it tells of, never in front: who reads the mark takes it away and reads the page)
        hits = [x_ for x_ in q['extra'] if x_.startswith('\ts.Hit(')]; o = hits + o + [x_ for x_ in q['extra'] if x_ not in hits] + cards + ['\tif (s.Stopped()) return;'] + tail
        L[i:q['end']] = [x_ + nl for x_ in o]; stop = i + len(o) - 1
        if shadow:
            ins = {}
            for x, got in shadow.items():
                w = {p[0]: p[1] for p in P}[x]; lo = own[1] + x; v = pre[x]; T = _T[8 if w == 8 else 4]
                have = set()
                for k_, _, a, b, val in got: have |= set(range(a, a + b))
                start = '0' if have >= set(range(lo, lo + w)) else 'REX_LOAD_D_U%d(REX_RQ(%s), %d)' % (8 * w, own[0], lo)
                ins.setdefault(got[0][0], ([], []))[0].append('\t%s = %s;' % (v, start))
                for k_, _, a, b, val in got:
                    sh = 8 * (w - (a - lo) - b); mask = (1 << (8 * b)) - 1
                    t = '(%s)(%s)(%s)' % (T, _T[b], val); t = '%s << %d' % (t, sh) if sh else t
                    ins.setdefault(k_, ([], []))[1].append('\t%s = %s;' % (v, t if b == w else '(%s & ~((%s)0x%Xu%s << %d)) | (%s)' % (v, T, mask, 'll' if w == 8 else '', sh, t)))
            for k_ in sorted(ins, reverse=True):
                a, b = ins[k_]; L[k_ + 1:k_ + 1] = [x_ + nl for x_ in b]; L[k_:k_] = [x_ + nl for x_ in a]; stop += len(a) + len(b)
            # declared at the head of the function: a jump may pass over the place
            h = next(k_ for k_ in range(first, -1, -1) if 'PPCContext' in L[k_] and L[k_].rstrip().endswith('{'))
            L[h + 1:h + 1] = ['\tuint%d_t %s{};%s' % (64 if {p[0]: p[1] for p in P}[x] == 8 else 32, pre[x], nl) for x in shadow]; stop += len(shadow); held += len(shadow)
        i = stop; n += 1
    return ('\n'.join(L) if n else s), n, held, serial
def _pch(root):
    p = root + '/app/generated/renut_pch.h'
    with open(p, encoding='utf-8', newline='') as f: h = f.read()
    if 'REX_COPY_APART' in h: return
    nl = '\r\n' if '\r\n' in h else '\n'; wr(p, h.rstrip() + nl + nl.join(_PCH67.strip().split('\n')) + nl)
def i5567_copy_turns_in_blocks(root):
    """A copy loop with a constant count whose turns were written out (2311): load, step, store, step, count. All elements go in pieces of 8 bytes, 32 at a time, behind one test whether the target begins in the source's first 32
    bytes (then the turns as they were); the pointers and the count get their last values at once. Where the source is the function's own frame and it stored parts of a piece in the straight stretch above, the piece is
    put together in a register beside those stores (the wide load would wait until the narrow stores have left the store buffer). Exact: the same bytes in the same places, the stores stay."""
    n = k = held = serial = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a, b, serial = _file67(s, serial)
        if a: n += a; k += 1; held += b; wr(f, t)
    if n: _pch(root)
    print('i5567_copy_turns_in_blocks: %d places in %d files, %d pieces put together' % (n, k, held))
IDEAS['i5567_copy_turns_in_blocks'] = i5567_copy_turns_in_blocks

# ---- 5568: a copy loop with its count in ctr
_LOADK = re.compile(r'\t(%s)\.u64 = (REX_VALUE_LOAD\()?REX_LOAD_(?:I_|D_)?U(16|32|64)\(%s(?:, (-?\d+))?\)(?(2)\));\Z' % (_R, _AD))
_STOREK = re.compile(r'\t(\{ )?BANJO_HOT_STORE_(?:D_)?U(16|32|64)(_C)?\(%s(?:, (-?\d+))?, (%s)\.u\2\);(?(1) (?:REX_CARD\((%s)\.u(?:64|32)\); )?\})\Z' % (_AD, _R, _R))
_BACK = re.compile(r'\tif \(((?:\w+\.)?ctr)\.u32 != 0\) goto (loc_\w+);\Z')
_STOPPED = re.compile(r'\tif \(s\.Stopped\(\)\) (?:return;|\{[^{}]*return; \})\Z')
_BAR = re.compile(r'\t(?:REX_FORGET\(\)|REX_LOOP_BARRIER\w*\(\)|s\.Hit\(\d+\));\Z')
def _loop68(L, z_, t_):
    """the loop from the label at T_ to the jump back at Z_: (S, D, bytes a turn, up or down, offset of the first load, of the first store, marks a page, what follows a store, count) or None"""
    r = S = D = None; at = {}; es = ed = None; card = False; stop = ''; cnt = 0; ctr = _BACK.match(_strip(L[z_]))[1]
    for k in range(t_ + 1, z_):
        t = _strip(L[k])
        if _calm(t) or _BAR.match(t): continue
        m = _LOADK.match(t)
        if m:
            if r: return None
            r, S, z = m[1], m[4] or m[5], int(m[3]) // 8; es = at.get(S, 0) + int(m[6] or 0); continue
        m = _STOREK.match(t)
        if m:
            if not r or D or m[7] != r or int(m[2]) // 8 != z: return None
            D = m[4] or m[5]; ed = at.get(D, 0) + int(m[6] or 0); card |= bool(m[3] or m[8])
            if m[8] and (m[8] != D or m[6]): return None
            continue
        if _STOPPED.match(t):
            if not D or stop: return None
            stop = t; continue
        if t == '\t--%s.u64;' % ctr: cnt += 1; continue
        m = _STEP.match(t)
        if m and m[1] == m[3] and m[1] != r and m[2] != 'REX_LOW_' and m[1] not in at: at[m[1]] = int(m[4]); continue
        m = _CARD.match(t)
        if m and m[1] == D and 0 <= ed - at.get(D, 0) - int(m[2] or 0) <= 4: card = True; continue        # (a mark speaks for the bytes just behind it, too)
        return None
    if not D or not stop or cnt != 1 or not _apart(r, S, D) or set(at) != {S, D} or at[S] != at[D] or abs(at[S]) != z: return None
    return S, D, z, at[S], es, ed, card, stop, ctr
def _file68(s):
    if '.u32 != 0) goto loc_' not in s: return s, 0
    L = s.split('\n'); n = 0; rare = False; head = 0; i = -1
    while i + 1 < len(L):
        i += 1; t = _strip(L[i])
        if 'PPCContext' in t and t.endswith('{'): h = re.match(r'(?:.*\b)?static .*?\b([fo])_sub_\w+\(PPCContext', t); rare = bool(h) and h[1] == 'o'; head = i
        m = None if rare else _BACK.match(t)
        if not m: continue
        a = i - 1
        while a > head and not re.match(r'loc_\w+:', L[a]): a -= 1
        if _strip(L[a]).split(':')[0] != m[2] or a <= head: continue
        e = next(k for k in range(i, len(L)) if L[k].startswith('}'))
        if len(re.findall(r'\b%s\b' % m[2], '\n'.join(L[head:e]))) != 2: continue          # (the loop is entered at its head alone, from above)
        q = _loop68(L, i, a); hits = [_strip(x_) for x_ in L[a:i] if x_.startswith('\ts.Hit(')]
        if not q: continue
        S, D, z, by, es, ed, card, stop, ctr = q; nl = '\r' if L[a].endswith('\r') else ''; N = 32 // z
        if by < 0: es += z - 32; ed += z - 32
        ad = lambda r, o: 'REX_ADDR_D(REX_RQ(%s), %d)' % (r, o); x, y = (ad(D, ed), ad(S, es)) if by > 0 else (ad(S, es), ad(D, ed))
        o = ['\tif (%s.u32 > %d && REX_COPY_APART(%s, %s, 32u)) {  // batch 11, idea 5568: %d elements at a time, %swards; the last ones by the loop' % (ctr, N, x, y, N, 'up' if by > 0 else 'down'), '\tdo {'] + hits * N
        o += ['\tconst uint64_t rex_u%d_ = REX_LOAD_D_U64(REX_RQ(%s), %d);' % (k, S, es + k) for k in (0, 8, 16, 24)]
        o += ['\tBANJO_HOT_STORE_D_U64(REX_RQ(%s), %d, rex_u%d_);' % (D, ed + k, k) for k in (0, 8, 16, 24)]
        if card: o += ['\tREX_CARD((u32)(%s.u32) + (u32)(%d));' % (D, ed + k) for k in (0, 32 - z)]
        o += [stop, '\t%s.s64 = %s.s64 + %d; __asm__("" : "+r"(%s.u64));' % (S, S, N * by, S), '\t%s.s64 = %s.s64 + %d; __asm__("" : "+r"(%s.u64));' % (D, D, N * by, D), '\t%s.u64 -= %d;' % (ctr, N), '\t} while (%s.u32 > %d);' % (ctr, N), '\t}']
        L[a:a] = [x_ + nl for x_ in o]; i += len(o); n += 1
    return ('\n'.join(L) if n else s), n
def i5568_copy_loop_in_blocks(root):
    """A loop that copies one element a turn, upwards or downwards, with its count in ctr (memmove's own loops): while more than 32 bytes are left and the target does not begin in the 32 bytes the source reads next, 32 bytes
    go at once; the loop does the rest and sets every register as before. Exact: the same bytes in the same places."""
    n = k = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a = _file68(s)
        if a: n += a; k += 1; wr(f, t)
    if n: _pch(root)
    print('i5568_copy_loop_in_blocks: %d places in %d files' % (n, k))
IDEAS['i5568_copy_loop_in_blocks'] = i5568_copy_loop_in_blocks

# ---- 5569: the bytes of one element swapped from both ends
_LB = re.compile(r'\t(%s)\.u64 = (REX_VALUE_LOAD\()?REX_LOAD_(?:I_|D_)?U8\(%s(?:, 0)?\)(?(2)\));\Z' % (_R, _AD))
_SB = re.compile(r'\tBANJO_HOT_STORE_(?:D_)?U8(_C)?\(%s(?:, 0)?, (%s)\.u8\);\Z' % (_AD, _R))
_BACKC = re.compile(r'\tif \(!(cr\d)\.eq\) goto (loc_\w+);\Z')
_CARD2 = re.compile(r'\tREX_CARDS2\((%s)\.u64(?: \+ \(uint64_t\)\(int64_t\)\((-?\d+)\))?, (%s)\.u64(?: \+ \(uint64_t\)\(int64_t\)\((-?\d+)\))?\);\Z' % (_R, _R))
def _loop69(L, z_, t_):
    """the loop from the label at T_ to the jump back at Z_ swaps [A] and [B], A up, B down, C turns: (A, B, C, register of [A], of [B], marks pages, what follows a store, the compare) or None"""
    load = {}; st = []; at = {}; card = 0; stop = ''; cmp_ = None; cr = _BACKC.match(_strip(L[z_]))[1]
    for k in range(t_ + 1, z_):
        t = _strip(L[k])
        if _calm(t) or _BAR.match(t): continue
        m = _LB.match(t)
        if m:
            p = m[3] or m[4]
            if st or p in load or p in at or m[1] in load or len(load) == 2 or m[1] in [q[0] for q in load.values()]: return None
            load[p] = (m[1], bool(m[2])); continue
        m = _SB.match(t)
        if m:
            p = m[2] or m[3]
            if len(load) != 2 or p not in load or p in at or p in st or m[4] == load[p][0] or m[4] not in [q[0] for q in load.values()]: return None
            st.append(p); card |= 4 * bool(m[1]); continue
        if _STOPPED.match(t):
            if stop not in ('', t): return None
            stop = t; continue
        m = _STEP.match(t)
        if m and m[1] == m[3] and m[2] != 'REX_LOW_' and m[1] not in at and int(m[4]) in (1, -1): at[m[1]] = int(m[4]); continue
        m = _CARD2.match(t)
        if m and len(st) == 2 and {m[1], m[3]} == set(st) and -1 <= at.get(m[1], 0) + int(m[2] or 0) <= 0 and -1 <= at.get(m[3], 0) + int(m[4] or 0) <= 0: card = 3; continue        # (a mark speaks for the bytes just behind it, too)
        m = re.match(r'\t%s\.compare<u?int32_t>\((%s)\.[us]32, 0, xer\);\Z' % (cr, _R), t)
        if m and at.get(m[1]) == -1 and not cmp_: cmp_ = (m[1], t); continue
        return None
    if len(st) != 2 or not stop or not cmp_ or len(at) != 3: return None
    C = cmp_[0]; A = [p for p in load if at.get(p) == 1]; B = [p for p in load if at.get(p) == -1]
    if len(A) != 1 or len(B) != 1 or not _apart(C, A[0], B[0], load[A[0]][0], load[B[0]][0]): return None
    return A[0], B[0], C, load[A[0]], load[B[0]], card, stop, cmp_[1]
def _file69(s):
    if '.eq) goto loc_' not in s or 'STORE_D_U8' not in s: return s, 0
    L = s.split('\n'); n = 0; rare = False; head = 0; i = -1
    while i + 1 < len(L):
        i += 1; t = _strip(L[i])
        if 'PPCContext' in t and t.endswith('{'): h = re.match(r'(?:.*\b)?static .*?\b([fo])_sub_\w+\(PPCContext', t); rare = bool(h) and h[1] == 'o'; head = i
        m = None if rare else _BACKC.match(t)
        if not m: continue
        a = i - 1
        while a > head and not re.match(r'loc_\w+:', L[a]): a -= 1
        if _strip(L[a]).split(':')[0] != m[2] or a <= head: continue
        e = next(k for k in range(i, len(L)) if L[k].startswith('}'))
        if len(re.findall(r'\b%s\b' % m[2], '\n'.join(L[head:e]))) != 2: continue
        q = _loop69(L, i, a); hits = [_strip(x_) for x_ in L[a:i] if x_.startswith('\ts.Hit(')]
        if not q: continue
        A, B, C, (ra, va), (rb, vb), card, stop, cmp_ = q; nl = '\r' if L[a].endswith('\r') else ''
        val = lambda v, x: 'REX_VALUE_LOAD(%s)' % x if v else x; o = []
        for turns, w, u in ((2, 4, 32), (1, 2, 16)):
            o += ['\t%sif (%s.u32 == %du && %s.u32 - %s.u32 == %du) {%s' % ('} else ' if o else '', C, turns, B, A, w - 1, '' if o else '  // batch 11, idea 5569: the element is a word or a halfword, its bytes turned at once'),
                  *hits * turns, '\tconst uint%d_t rex_te_ = REX_LOAD_D_U%d(REX_RQ(%s), 0);' % (u, u, A), '\tBANJO_HOT_STORE_D_U%d(REX_RQ(%s), 0, __builtin_bswap%d(rex_te_));' % (u, A, u)]
            if card: o += ['\tREX_CARDS2((u32)(%s.u32), (u32)(%s.u32));' % (A, B)]
            # (what the last turn loaded: the two bytes in the middle)
            o += [stop, '\t%s.u64 = %s;' % (ra, val(va, '(uint32_t)(uint8_t)(rex_te_ >> 8)' if turns == 1 else '(uint32_t)(uint8_t)(rex_te_ >> 16)')), '\t%s.u64 = %s;' % (rb, val(vb, '(uint32_t)(uint8_t)rex_te_' if turns == 1 else '(uint32_t)(uint8_t)(rex_te_ >> 8)')),
                  '\t%s.s64 = %s.s64 + %d;' % (A, A, turns), '\t%s.s64 = %s.s64 + -%d;' % (B, B, turns), '\t%s.s64 = %s.s64 + -%d;' % (C, C, turns), cmp_]
        o.append('\t} else {'); L[i + 1:i + 1] = ['\t}' + nl]; L[a:a] = [x_ + nl for x_ in o]; i += len(o) + 1; n += 1
    return ('\n'.join(L) if n else s), n
def i5569_bytes_turned_at_once(root):
    """A loop that swaps two bytes a turn, one pointer going up and one going down (the byte order of an element of any size): where it has two turns and four bytes, or one turn and two, the element is loaded, turned and stored
    as one; else the loop. Every register ends as the loop leaves it. Exact: the same bytes in the same places."""
    n = k = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a = _file69(s)
        if a: n += a; k += 1; wr(f, t)
    print('i5569_bytes_turned_at_once: %d places in %d files' % (n, k))
IDEAS['i5569_bytes_turned_at_once'] = i5569_bytes_turned_at_once

# ---- 5570: narrow loads inside eight bytes of one object
_NARROW = re.compile(r'\t(?P<d>%s)\.u64 = (?P<v>REX_VALUE_LOAD\()?(?P<q>REX_Q16\()?REX_LOAD_(?:D_|I_)?U(?P<z>8|16)\((?P<b>REX_RQ[A-Z]*\((?P<r1>%s)(?:, -?\d+)?\)|(?P<r2>%s)\.u32)(?:, (?P<o>-?\d+))?\)(?(q)\))(?(v)\));\Z' % (_R, _R, _R))
_CALM70 = re.compile(r'\t(?:(?:%s|(?:l_|ll_)?fb?\d+)\.\w+ = [^;{}]*;|cr\d\.compare<\w+>\([^;{}]*\);|REX_PF_\w+\([^;{}]*\);|ea = [^;{}]*;)?\Z' % _R)
_HARD70 = re.compile(r'STORE|_sub_|CALL|BARRIER|SYNC|GUEST|asm|fence|INTERLOCKED|DCB|__imp|REX_MM|_CARD|LOADV')
_PUT70 = re.compile(r'(?:STORE_(?:D_)?|REX_STORE_RUN\d\(\w+, )(U8|U16|U32|F32BE|U64|F64BE)\w*(?:\(|, \w+, )(?:REX_\w+\()?(%s)(?:\.u32)?\)?(?:, (-?\d+))?,' % _R)
def _fresh70(L, i, b, o, size, back=40):
    """a store narrower than SIZE to one of the bytes, or one of which that cannot be told off the same register, a few lines before: the load would wait until it has left the store buffer"""
    for l in L[max(0, i - back):i]:
        if 'STORE' not in l: continue
        for m in _PUT70.finditer(l):
            z = {'U8': 1, 'U16': 2, 'U32': 4, 'F32BE': 4}.get(m[1], 8); d = int(m[3] or 0)
            if m[2] == b and z < size and d < o + size and o < d + z: return True
    return False
def _file70(s):
    if len(re.findall(r'REX_LOAD_(?:D_|I_)?U(?:8|16)\(', s)) < 2: return s, 0, 0
    L = s.split('\n'); n = k_ = 0; rare = False; gone = set()
    for i in range(len(L)):
        t = _strip(L[i])
        if 'PPCContext' in t and t.endswith('{'): h = re.match(r'(?:.*\b)?static .*?\b([fo])_sub_\w+\(PPCContext', t); rare = bool(h) and h[1] == 'o'
        a = None if rare or i in gone else _NARROW.match(t)
        if not a: continue
        b0 = a['r1'] or a['r2']
        if _same(a['d'], (b0,)) or re.fullmatch(r'(?:ctx\.|l_|ll_|m_)r1', b0): continue
        G = [(i, a)]; used = set(); wrote = {a['d']}
        for j in range(i + 1, min(len(L), i + 60)):
            l = _strip(L[j]); q = _NARROW.match(l) if j not in gone else None
            if q and (q['r1'] or q['r2']) == b0 and not _same(q['d'], used | wrote | {b0}): G.append((j, q)); wrote.add(q['d']); continue      # (nobody has read or written its register since the first)
            if not _calm(l) and (not _CALM70.match(l) or _HARD70.search(l)): break
            x = re.match(r'\t(%s)\.\w+ = ' % _R, l); used |= names(l)
            if x and _same(x[1], (b0,)): break
        P = [(int(m['o'] or 0), int(m['z']) // 8, j, m) for j, m in G]; best = None
        for lo in {p[0] for p in P if p[0] <= P[0][0]}:              # the window of eight bytes that begins with one of them and holds the first and the most others
            for size in (4, 8):
                W = [p for p in P if lo <= p[0] and p[0] + p[1] <= lo + size]
                if P[0] in W and len(W) > 1 and (not best or len(W) > len(best[2])): best = (lo, size, W)
        if not best: continue
        lo, size, W = best; hi = max(p[0] + p[1] for p in W)
        if hi - lo < size: size = next(z for z in (4, 8) if z >= hi - lo); lo = max(p[0] for p in W if p[0] == min(q[0] for q in W))
        if len(W) == 2 and W[0][1] == W[1][1] and hi - lo == 2 * W[0][1] and not (W[0][1] == 2 and lo & 3): continue      # (two bytes or two halfwords beside each other: 5559's)
        if hi - lo < size: lo = hi - size if lo + size > hi and (hi - size) % size == 0 else lo
        if lo + size > hi and lo == min(p[0] for p in W): continue   # (it would read bytes behind the last one, perhaps of a page nobody asked for)
        if lo < min(p[0] for p in W): continue
        if _fresh70(L, i, b0, lo, size): continue
        base = {p[3]['b'] for p in W}; b = base.pop() if len(base) == 1 else 'REX_RQ(%s)' % b0; u = 8 * size; low = all(p[1] == 1 for p in W); o = []
        for d, z, j, m in W:
            sh = 8 * (d - lo) if low else 8 * (lo + size - d - z); v = '(uint32_t)(rex_nw_ >> %d)' % sh if sh else '(uint32_t)rex_nw_'; v = '(uint32_t)(uint%d_t)(rex_nw_%s)' % (8 * z, ' >> %d' % sh if sh else ''); o.append('%s.u64 = %s;' % (m['d'], 'REX_VALUE_LOAD(%s)' % v if m['v'] else v))
        cr = '\r' if L[i].endswith('\r') else ''; ld = 'REX_LOAD_D_U%d(%s, %d)' % (u, b, lo)
        for d, z, j, m in W[1:]: L[j] = '\t// (idea 5570: this load is part of the one above)' + cr; gone.add(j)
        L[i] = '\t{ const uint%d_t rex_nw_ = %s; %s }  // batch 11, idea 5570: %d narrow loads at once' % (u, '__builtin_bswap%d(%s)' % (u, ld) if low else ld, ' '.join(o), len(W)) + cr; gone.add(i); n += 1; k_ += len(W) - 1
    return '\n'.join(L), n, k_
def i5570_narrow_loads_at_once(root):
    """Bytes and halfwords of one object, read in one straight stretch by the same register, that begin and end with a window of four or eight bytes: one load of the window, each value taken out of it (5559 does the two that
    lie beside each other). Exact: both ends of the window are read by the guest on the same way, so the bytes between lie on pages it reads; no store, call or fence of the function stands between the loads."""
    n = k = w = 0
    for f in _files(root):
        with open(f, encoding='utf-8', newline='') as x: s = x.read()
        t, a, b = _file70(s)
        if a: n += a; w += b; k += 1; wr(f, t)
    print('i5570_narrow_loads_at_once: %d places in %d files, %d loads less' % (n, k, w))
IDEAS['i5570_narrow_loads_at_once'] = i5570_narrow_loads_at_once
