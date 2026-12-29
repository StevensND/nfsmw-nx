"""Port 1291 (tools/codegen_batch9.py): i3501, i3508b, i3505."""
import glob, os, re, sys
PCH = lambda root: root + '/app/generated/renut_pch.h'
CPU = lambda root, f: root + '/app/src/cpu/' + f
def rd(p): return open(p, encoding='utf-8', newline='').read().replace('\r\n', '\n')
def wr(p, t):  # the file keeps its line ends
    crlf = os.path.isfile(p) and b'\r\n' in open(p, 'rb').read(4000)
    open(p, 'w', encoding='utf-8', newline='').write(t.replace('\n', '\r\n') if crlf else t)
def hotsub(root, rx, to, flags=0):
    """a regular expression over every hot copy"""
    n = f = 0; r = re.compile(rx, flags)
    for p in HOT(root):
        s = rd(p); t, k = r.subn(to, s)
        if k: wr(p, t); n += k; f += 1
    return n, f
QB = lambda n: '.pushsection .text.hot.rex_quiet.%s, \\"axG\\", %%progbits, %s, comdat\\n.p2align 5\\n.weak %s\\n.hidden %s\\n.type %s, %%function\\n%s:\\n' % ((n,) * 6)
QE = lambda n: '.size %s, . - %s\\n.popsection\\n' % (n, n)
def asmtext(name, body):
    return '__asm__("%s"\n%s    "%s");\n' % (QB(name), ''.join('    "  %s\\n"\n' % l if not l.endswith(':') else '    "%s\\n"\n' % l for l in body.strip().split('\n')), QE(name))
MARK_OLD = 'adr x17, 1f\\n\\tb RexQuietCardMark_%w0\\n1:'
def i3501_card_mark_by_bl(root):
    """The seldom way of a store card's look in the pch: `bl RexCardMarkBl_wN` (sdk/src/core/quiet_calls_switch.cpp), with x30 named as changed (and x16, a far branch's veneer: port 1541), in place of
    `adr x17, 1f; b RexQuietCardMark_wN; 1:`: one instruction less behind every one of 8,000 stores, and a return the processor's return stack knows. Exact: the
    same card, barrier and group stores in the same order; every other register and the flags come back as they were. (cpu/banjo_hot_card_runs.h and
    cpu/banjo_hot_common.h have it written so.)"""
    s = rd(PCH(root)); f = lambda m: m.group(0).replace(MARK_OLD, 'bl RexCardMarkBl_%w0').replace('"x16", "x17"', '"x16", "x30"')
    s, n = re.subn(r'__asm__ volatile\("adr x17, 1f\\n\\tb RexQuietCardMark_%w0\\n1:"[^\n]*', f, s)
    if n < 1: raise RuntimeError('i3501: no mark in the pch')
    wr(PCH(root), s); print('i3501_card_mark_by_bl: %d places' % n)
import re, collections
HD=re.compile(r'^[^\t/#].*\bvoid ([fo])_sub_([0-9A-F]{8})\(.*\{\s*$')
def bodies(L):
    i=0
    while i<len(L):
        m=HD.match(L[i])
        if m:
            j=i+1
            while not L[j].startswith('}'): j+=1
            yield m.group(1),m.group(2),i,j; i=j
        i+=1
def i3505_declined_native_by_stub(root):
    """`if (!Native(ctx, base, s)) { f_sub_X(ctx, base, s); ..}`: the generated body (gnu::cold) runs when a hand native declines its arguments, hardly ever; but as an
    ordinary call it changes x0-x18, so what the usual way keeps over the native lies in saved registers or on the stack. The call goes through one shared stub that
    puts x0-x18 back. Exact: the same call with the same arguments; the guest's registers are in the context, as before. The stub has .cfi lines like the base's RexGuestCall
    (fixed_ctx_switch.cpp): an exception thrown in a hook can pass through."""
    p = PCH(root); s = rd(p)
    ints = [(i, i + 1) for i in range(0, 18, 2)] + [(18, 30)]; qs = [(i, i + 1) for i in range(8, 16, 2)]; size = 16 * len(ints) + 32 * len(qs)
    mem = lambda op: ''.join('%s x%d, x%d, [sp, #%d]\n' % (op, a, b, 16 * k) for k, (a, b) in enumerate(ints)) + ''.join('%s q%d, q%d, [sp, #%d]\n' % (op, a, b, 16 * len(ints) + 32 * k) for k, (a, b) in enumerate(qs))
    s += '\n// Batch 10, idea 3505: a declined native\'s body, called through a stub that keeps x0-x18.\n#if defined(__SWITCH__) && defined(__aarch64__)\n' + \
         asmtext('RexKeptCall', '.cfi_startproc\nsub sp, sp, #%d\n.cfi_def_cfa_offset %d\n%s.cfi_offset 30, %d\nmov x0, x27\nblr x17\n%sadd sp, sp, #%d\n.cfi_restore 30\n.cfi_def_cfa_offset 0\nret\n.cfi_endproc' % (size, size, mem('stp'), 16 * len(ints) - 8 - size, mem('ldp'), size)).replace('.text.hot.', '.text.unlikely.') + """
#define REX_DECLINED(f, base, s)                                                                                       \\
  do {                                                                                                                 \\
    register uint8_t* rex_k1_ __asm__("x1") = (base);                                                                  \\
    register void* rex_k2_ __asm__("x2") = (void*)&(s);                                                                \\
    __asm__ __volatile__("adrp x17, %2\\n\\tadd x17, x17, :lo12:%2\\n\\tbl RexKeptCall" : : "r"(rex_k1_), "r"(rex_k2_), "S"(static_cast<void (*)(PPCContext&, uint8_t*, std::remove_reference_t<decltype(s)>&)>(&f)) \\
                         : "x16", "x17", "x30", "cc", "memory", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", \\
                           "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");                \\
  } while (0)
#else
#define REX_DECLINED(f, base, s) f(ctx, base, s)
#endif
"""
    wr(p, s)
    n, f = hotsub(root, r'(if \(!::banjo::hand::\w+::Native\(ctx, base, s\)\) \{ )(f_sub_[0-9A-F]{8})\(ctx, base, s\);', r'\1REX_DECLINED(\2, base, s);')
    print('i3505_declined_native_by_stub: %d places' % n)
_HD = re.compile(r'^[^\t/#].*\bvoid ([fo])_sub_([0-9A-F]{8})\(.*\{\s*$')
_PR = re.compile(r'REX_PROMOTED_IS\(ctr\.u32, 0x([0-9A-F]{8})u\)')
_LD = re.compile(r'^\t+((?:ctx\.|l_)?r\d+)\.u64 = REX_LOAD(?:_D)?_U32\(((?:ctx\.|l_)?r\d+)\.u32(?:, (-?\d+))?\);')
_CP = re.compile(r'^\t+((?:ctx\.|l_)?r\d+)\.[us]64 = ((?:ctx\.|l_)?r\d+)\.[us]64;')
_ALONE = re.compile(r'[ \t]*(?://.*)?\r?$')   # nothing behind a statement whose line is replaced
_CT = re.compile(r'^\t+ctr\.u64 = ((?:ctx\.|l_)?r\d+)\.u64;')
_WR = re.compile(r'(?<![\w.])((?:ctx\.|l_)?r\d+)\.(?:u64|s64|u32|s32) = ')
if (TOOLS_ := os.path.dirname(os.path.dirname(os.path.abspath(globals().get('__file__') or 'x')))) not in sys.path: sys.path.append(TOOLS_)
from line_reader import handed, strip_cmt
def _written(l):
    """the integer registers a line writes: by an assignment, or by a macro or function they are handed to (REX_SKIP_COPY(l_r3, ..) moves the pointers on)"""
    return _WR.findall(l) + [r for r in handed(strip_cmt(l))[0] if re.match(r'(?:ctx\.|l_)?r\d', r)]
_DIRTY = re.compile(r'STORE|SAVE|REX_SILENT|INTERLOCKED|CAS|f_sub_|\bsub_[0-9A-F]{8}\(|CALL|Native\(|MEMCPY|memcpy|dcbz|DCBZ|SYNC|FENCE|__sync|barrier\(|BARRIER')
_CALLS = re.compile(r'f_sub_|\bsub_|CALL|CAS|INTERL|BARRIER')
_FRAME = re.compile(r'REX_R1\(|REX_CHAIN_STORE|REX_DEAD_(?:LR_)?SAVE|REX_STACK_VEC')
def _vchain(L, i, n):
    """a promoted call's way back: ctr <- r <- load(table + S) <- load(object + 0): (object, S, line of the table's load, line of the slot's load, line of ctr, r)"""
    r = q2 = None
    for j in range(i - 1, max(n, i - 30), -1):
        k = L[j]
        if k[:1] != '\t' or 'goto' in k: return None
        if r is None:
            c = _CT.match(k)
            if c:
                if not _ALONE.match(k, c.end()): return None
                r = c.group(1); jc = j
            continue
        y = _LD.match(k)
        if q2 is None:
            if y and y.group(1) == r:
                if not _ALONE.match(k, y.end()): return None
                q2 = y.group(2); S = int(y.group(3) or 0); js = j
            elif r in _written(k): return None
        else:
            if y and y.group(1) == q2 and not int(y.group(3) or 0): return y.group(2), S, j, js, jc, r
            if q2 in _written(k): return None
    return None
def _own_sites(L, n, e):
    """promoted virtual calls of a member on the object r3 pointed to at its entry, where no way from the entry to the table's load has a store outside the own frame, a call or a barrier"""
    lab = {L[i][4:12]: i for i in range(n + 1, e) if L[i].startswith('loc_')}; st = {n + 1: frozenset(['l_r3'])}; out = {}; work = [n + 1]
    while work:
        i = work.pop(); own = set(st[i])
        def flow(j, o):
            old = st.get(j); new = frozenset(o) if old is None else old & o
            if new != old: st[j] = frozenset(new); work.append(j)
        k = i
        while k < e:
            l = L[k]
            if k != i and l.startswith('loc_'): flow(k, own); break
            x = _PR.search(l)
            if x:
                c = _vchain(L, k, n); out[k] = (x.group(1), c[1]) if c and l.count('REX_PROMOTED_IS') == 1 and c[2] >= i and c[0] in own else None
            if _DIRTY.search(l) and (not _FRAME.search(l) or _CALLS.search(l)): own = set()
            c = _CP.match(l); was = c and c.group(2) in own
            for r in _written(l): own.discard(r)
            if was: own.add(c.group(1))
            for g in re.findall(r'goto loc_([0-9A-F]{8})', l): flow(lab[g], own)
            if re.match(r'^\t(?:goto |return;|\{.*return; \}\s*$)', l) and not re.search(r'if \(s\.\w+\(\)\) return; \}\s*$', l): break
            k += 1
    return {k: v for k, v in out.items() if v}
def _known_class(root, name, one, word):
    """one: {(slot, function): the only class table that holds it there}; word(table, slot): the function there, None where the table has none"""
    k = 0; g = 0
    for p in HOT(root):
        L = rd(p).split('\n'); bodies = {}; f = False; n0 = 0; todo = []; ch = 0
        for i, l in enumerate(L):
            m = _HD.match(l)
            if m:
                f = m.group(1) == 'f'; n0 = i
                if f:
                    e = i + 1
                    while L[e][:1] != '}': e += 1
                    bodies[m.group(2)] = (i, e)
            x = _PR.search(l) if f else None
            if x and l.count('REX_PROMOTED_IS') == 1 and re.match(r'^\t+if \(REX_PROMOTED_IS\(', l) and re.search(r'\bf_sub_%s\(' % x.group(1), l): todo.append((i, n0, x.group(1)))
        sites = {}
        for i, n0, F in todo:
            if F not in bodies or F in sites: continue
            c = _vchain(L, i, n0); V = c and one.get((c[1], int(F, 16)))
            if V: sites[F] = _own_sites(L, *bodies[F])
        used = {}
        for i, n0, F in todo:
            c = _vchain(L, i, n0); V = c and one.get((c[1], int(F, 16))); S = sites.get(F)
            if not V or not S or c[2] + 1 > c[3] or not all(word(V, s2) == int(t2, 16) for t2, s2 in S.values()): continue
            o, slot, jt, js, jc, r = c; t = _LD.match(L[jt]).group(1)
            if o != 'l_r3' and not any(re.match(r'^\t+l_r3\.u64 = %s\.u64;' % re.escape(o), L[j]) for j in range(jt, i)): continue
            if any('l_r3' in _written(L[j]) and not re.match(r'^\t+l_r3\.u64 = %s\.u64;' % re.escape(o), L[j]) for j in range(jt + 1, i)): continue
            if any(_DIRTY.search(L[j]) for j in range(jt, i)) or any(re.search(r'(?<![\w.])%s(?!\w)|\bctr\b' % re.escape(r), L[j]) for j in range(js + 1, i) if j != jc): continue
            q = re.match(r'^(\t+)if \(REX_PROMOTED_IS\(ctr\.u32, 0x\w+u\)\)( \[\[likely\]\])? \{', L[i]); d = 0; e = None
            for y in range(q.end() - 1, len(L[i])):
                d += {'{': 1, '}': -1}.get(L[i][y], 0)
                if d == 0: e = y + 1; break
            z = re.match(r' else( \[\[unlikely\]\])? \{', L[i][e:])
            if not z: continue
            ch += 1; v = 'rex_table_%d' % i; cr = '\r' if L[i].endswith('\r') else ''
            A = re.sub(r'(\bf_sub_%s\([^;{}]*)\);' % F, r'{ const bool rex_told = true; \1, rex_told); }', L[i][q.end():e]); B = L[i][e + z.end():]
            L[js] = '%suint32_t %s; %s = %s.u32;  // idea 3508 (no initializer: gotos may pass it)%s' % (re.match(r'\t+', L[js]).group(0), v, v, t, cr); L[jc] = '\t// (ctr: below)' + cr
            L[i] = '%sif (%s == 0x%08Xu) [[likely]] { %s.u64 = 0x%su; ctr.u64 = 0x%su;%s else%s { %s.u64 = REX_LOAD_U32(%s + %du); ctr.u64 = %s.u64;%s' % (q.group(1), v, V, r, F, F, A, z.group(1) or '', r, v, slot, r, B)
            used[F] = S
        for F, S in used.items():
            for kk, (t2, s2) in S.items():
                if 'rex_table_%d ==' % kk in L[kk]: continue   # (a place of this rule itself, asked by its own table since: that answer stands)
                assert 'REX_PROMOTED_IS(ctr.u32, 0x%su)' % t2 in L[kk]; L[kk] = L[kk].replace('REX_PROMOTED_IS(ctr.u32, 0x%su)' % t2, 'rex_known || REX_PROMOTED_IS(ctr.u32, 0x%su)' % t2, 1); k += 1
            for i, l in enumerate(L):   # every call names what it knows: no default argument
                if l[:1] not in '\t/#}' and re.search(r'\bvoid f_sub_%s\(' % F, l):
                    a = l.rindex(')'); L[i] = l[:a] + ', [[maybe_unused]] const bool rex_known' + l[a:]
                elif 'f_sub_%s(' % F in l: L[i] = re.sub(r'(\bf_sub_%s\((?:(?!rex_told)[^;{}])*)\);' % F, r'{ const bool rex_told = false; \1, rex_told); }', l)
        if ch: wr(p, '\n'.join(L)); g += ch
    print('%s: %d places asked by the table, %d calls inside answered' % (name, g, k))
_TABLES = {}
def _class_tables(root):
    """The class tables of the image's read-only data (tools/trusted_calls.py's reader), once a process: ({(slot, function): the only table that holds it there}, word(table, slot)), or None
    where the driver gave no image (IMAGE_PATH)."""
    path = globals().get('IMAGE_PATH'); gen = root + '/app/generated'
    if not path: return None
    if (path, gen) not in _TABLES:
        tools = os.path.dirname(os.path.dirname(os.path.abspath(globals().get('__file__') or 'x')))   # (batch9/ lies in tools/)
        if os.path.isfile(tools + '/trusted_calls.py') and tools not in sys.path: sys.path.insert(0, tools)
        import io, guest_image, trusted_calls   # io.open: the driver's `open` would keep the image
        known = set()   # every function the generator registered, those with a name of their own too
        for p in glob.glob(gen + '/*_init.cpp'):
            with io.open(p, encoding='utf-8', errors='replace') as f: known.update(int(x, 16) for x in re.findall(r'\{ 0x([0-9A-Fa-f]{8}), \w+ \}', f.read()))
        with io.open(path, 'rb') as f: data = f.read()
        try: image = trusted_calls.Image(data, known or trusted_calls.functions_of(gen), guest_image.gen_image_base(gen))
        except SystemExit as e: raise RuntimeError(str(e))   # (not a PE image: this rule only is taken back)
        tables = {t: [image.word(a) for a in range(t, e, 4)] for t, e in image.end.items()}
        def word(t, s, tables=tables): return tables[t][s >> 2] if s >= 0 and not s & 3 and s >> 2 < len(tables[t]) else None
        _TABLES[path, gen] = {k: v[0] for k, v in image.at.items() if len(v) == 1}, word
    return _TABLES[path, gen]
def i3508b_known_class_in_inlined_member(root):
    """A promoted virtual call whose target F stands at this slot in ONE class table V of the image's read-only data asks for the table itself (table == V: idea 3810's test), and the inlined
    member F is told so: a virtual call F makes on the same object (r3 at its entry), with no store but to its own frame, no call and no barrier in between, reads the same table pointer, and
    the word at V + slot is a constant of the image: no table load, no slot load, no compare, no unknown-target arm. The tables come from the image (IMAGE_PATH, _class_tables); without one
    the rule does nothing. Exact: V's words cannot be written; the object's first word is the one just read (nothing of this thread wrote it; another thread's write in between could as well
    have come after). That V is the only table with F there is a matter of speed only: an object of any other table takes the usual way behind the test. (3508 with the game's own list.)"""
    t = _class_tables(root)
    if not t: print('i3508b_known_class_in_inlined_member: 0 places (no image given)'); return
    _known_class(root, 'i3508b_known_class_in_inlined_member', *t)
