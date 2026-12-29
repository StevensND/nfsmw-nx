"""tools/codegen_batch9.py: i650 (agent P, 2026-12-27); cut from scratch/b10 by work_P/cut.py. HOT comes from the runner."""
import glob, os, re
_CALLS650 = re.compile(r'sub_|\(ctx|\bREX_CALL_INDIRECT|\bRexCallTarget|\brex_target_function_|__imp__')
def i650_zero_test_by_compare(root):
    """`r11 = REX_CNTLZW(x); ..; r3 = (r11 >> 5) & 1;` is how the 360's compiler writes `return a == b;` (cntlzw, rlwinm 27,31,31). GCC makes sub, clz, lsr and then tests the bit; as
    `r3 = (x == 0)` the caller's test of it is one compare and jump. Exact: clz of 32 bits is 32 (bit 5 set) for zero only and below
    32 for every other number; the count itself still goes into its register for whoever reads it."""
    R = r'((?:l+_|ctx\.)?r\d+)'
    use = re.compile(r'^(\s*)' + R + r'\.u64 = \(\(' + R + r'\.u32 >> 5\) & 0x1u\);\s*$'); mk = re.compile(r'^(\s*)' + R + r'\.u64 = REX_CNTLZW\(' + R + r'\.u32\);\s*$')
    n = 0; k = 0
    for f in sorted(glob.glob(os.path.join(root, 'app/generated/hot/n_*.h'))):
        s = open(f, encoding='utf-8', newline='').read()
        if 'REX_CNTLZW(' not in s: continue
        t = s.split('\n'); ed = {}; pre = {}
        for i, l in enumerate(t):
            u = use.match(l.rstrip('\r'))
            if not u: continue
            for j in range(i - 1, max(-1, i - 40), -1):
                p = t[j].strip()
                if p.endswith(':') or p.startswith(('#', 'case ', 'default')) or '{' in p or '}' in p or 'goto ' in p or 'return' in p: j = -1; break
                m = mk.match(t[j].rstrip('\r'))
                if m and m.group(2) == u.group(3): break
                if re.search(r'\b' + re.escape(u.group(3)) + r'(?:\.\w+ (?:[-+|&^]|<<|>>)?= |(?!\.))', p) or _CALLS650.search(p): j = -1; break  # written, handed on by name, or a call (the register can be a reference to the context's own)
            else: j = -1
            if j < 0: continue
            if j not in pre: k += 1; pre[j] = (k, m.group(1), m.group(2), m.group(3))
            ed[i] = '%s%s.u64 = (rex_z%d_ == 0);' % (u.group(1), u.group(2), pre[j][0]); n += 1
        if not ed: continue
        for j, (q, a, d, x) in pre.items(): t[j] = '%suint32_t rex_z%d_; rex_z%d_ = %s.u32; %s.u64 = REX_CNTLZW(rex_z%d_);' % (a, q, q, x, d, q)
        for i, v in ed.items(): t[i] = v
        open(f, 'w', encoding='utf-8', newline='').write('\n'.join(t)); 
    print('i650_zero_test_by_compare: %d places' % n)
