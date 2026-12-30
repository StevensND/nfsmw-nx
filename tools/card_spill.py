"""card_spill.py --gen app/generated [--restore] [--spill 256]: port 1288's first step (2026-12-27, the memory round's agent ME; cpu/reset_guard.h).

One card statement can stand for a group of stores up to 4 KB long (tools/store_cards.py), so a mark on a page can mean bytes in the page
behind it. A group that reaches more than --spill bytes behind its card gets a second card at its last byte (4,095 behind the first where
the length is not known): every page a group touches then has a mark within --spill bytes in front of the bytes, or in it. The reset guard
counts on that; Renut's own checks look at the page in front and do not need it. More marks, none fewer, each after its stores. Runs
behind tools/card_order.py and in front of tools/reset_guard.py. A second run finds nothing; --restore gives the text back.

The groups are told apart by their register's name, so a store that a later rule of codegen_batch9.py wrote through another register, or as a form this
file does not know, is not seen here. tools/card_pages.py, the last step, follows the registers' values and gives such a store a mark of its own."""
import argparse, collections, glob, os, re, subprocess, sys
A = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
A.add_argument('--gen', required=True); A.add_argument('--restore', action='store_true'); A.add_argument('--spill', type=int, default=256)
A.add_argument('--only', default='', help='files with this in their names'); A.add_argument('--jobs', type=int, default=0); A.add_argument('--why', action='store_true', help='where a group\'s end is not known')
A = A.parse_args(); A.write = '' if A.restore else A.gen
FILES = [p for p in sorted(glob.glob(os.path.join(A.gen, 'hot', '*.h')) + glob.glob(os.path.join(A.gen, '*_recomp.*.cpp'))) if A.only in p]
if A.restore:
    k = 0
    for p in FILES:
        with open(p, encoding='utf-8', newline='') as f: text = f.read()
        if "the group's end" not in text and "the store's own page" not in text: continue
        t2 = re.sub(r" REX_CARD\([^;]*\); /\* the (?:group's end|store's own page) \*/", '', text)
        if t2 != text:
            k += 1
            with open(p, 'w', encoding='utf-8', newline='') as f: f.write(t2)
    for name in ('card_holes.txt', 'card_reach.h'):   # (port 2092: the marks are out, so is the tree's word for them)
        if os.path.exists(os.path.join(A.gen, name)): os.remove(os.path.join(A.gen, name))
    print('card_spill: %d files put back' % k); sys.exit()
SZ = {'U8': 1, 'U16': 2, 'U32': 4, 'U64': 8, 'F32BE': 4, 'F64BE': 8, 'F32ANY': 4, 'F64ANY': 8, 'F32X2BE': 8, 'V128': 16}
FUNC = re.compile(r'^(?:(?:\[\[[\w:, ]+\]\]|BANJO_HOT_ROOT_SPEC) )*static (?:inline )?(?:\[\[[\w:, ]+\]\] )?void f_\w+\(')
ST = re.compile(r'(?:BANJO_HOT_|REX_)STORE_D_(\w+?)(_C)?\((?:\(u32\)\(|REX_(?:RQ|KA)\()?((?:ctx\.)?\w+)\.(?:u|s)(?:32|64)\)?, (-?\d+), ')
# batch 9's stores: two neighbours in one (i837), sixteen or eight bytes by a host address (i1810 to i1814); a register in REX_RQ (i809) is the register
STW = re.compile(r'REX_STORE_(?:WORDS|SINGLES)_UP\((?:\(u32\)\(|REX_(?:RQ|KA)\()?((?:ctx\.)?\w+)\.(?:u|s)(?:32|64)\)?, (-?\d+), [^;]*, -?\d+, (\d+)\)')  # (5536b: n words one after the other)
ST2 = re.compile(r'REX_STORE_RUN2\(\w+, (U16|U32|U64), \w+, (?:\(u32\)\(|REX_(?:RQ|KA)\()?((?:ctx\.)?\w+)\.(?:u|s)(?:32|64)\)?, (-?\d+), ')
STV = re.compile(r'\b(?:vst1q?_u8|REX_SL[24]_STORE|REX_SP_STORE|simde_mm_storeu_si128)\((?:\([\w ]+\*\))?REX_ADDR_D\((?:\(u32\)\(|REX_(?:RQ|KA)\()?((?:ctx\.)?\w+)\.(?:u|s)(?:32|64)\)?, (-?\d+)\)')
RQ = re.compile(r'\bREX_(?:RQ(?:EZ|[EZHN])?|U32Z)\(((?:ctx\.)?\w+)(?:, \w+)?\)')  # (i809 and its later forms: the register, read as a 64-bit index)
BASED = re.compile(r'\bBANJO_HOT_STORE_B_(\w+)\(\w+, ')  # (batch 10's 5456: base + d made once in front of the loop; the register and d stand behind it)
SUM1 = re.compile(r'^(\s*(?:ctx\.)?\w+)\.u64 = REX_(?:SUM_ONE|LOW_)\(((?:ctx\.)?\w+\.s64 \+ -?\d+)\);')  # (batch 10's 5463 and 5426: the same sum)
STX = re.compile(r'(?:BANJO_HOT_|REX_)STORE_(U8|U16|U32|U64|F32BE|F64BE|F32ANY|F64ANY)\(')
CARD = re.compile(r'REX_CARD\(\(u32\)\(((?:ctx\.)?\w+)\.(?:u|s)(?:32|64)\)(?: \+ \(u32\)\((-?\d+)\))?\);(?! /\* the store.s own page \*/)')
BUMP = re.compile(r'^\s*((?:ctx\.)?\w+)\.(?:s64|u64) = \1\.(?:s64|u64) ([+-]) (-?\d+);\s*$')
WRITE = re.compile(r'(?<![\w.])((?:ctx\.)?(?:l_|ll_|t_|m_)?r\d+|(?:x|y|rex_t)_r\d+_)\.(?:s64|u64|u32|s32|u8|u16) = ')
CONST = re.compile(r'^\s*((?:ctx\.)?\w+)\.s64 = (-?\d+);\s*$')
ADDK = re.compile(r'^\s*((?:ctx\.)?\w+)\.s64 = ((?:ctx\.)?\w+)\.s64 \+ (-?\d+);\s*$')
STKR = re.compile(r'^(?:ctx\.)?(?:l_|ll_)?r1l?$')
n = collections.Counter(); span = collections.Counter(); holes = collections.Counter(); lost = collections.Counter(); ex = []
for p in FILES:
    text = open(p, encoding='utf-8').read(); t2 = text
    L = t2.split('\n'); on = False; pend = {}; val = {}; ch = t2 != text; hot = p.replace('\\', '/').split('/')[-2] == 'hot'
    for k, l in enumerate(L):
        if hot and FUNC.match(l): on, pend, val = True, {}, {}
        if not on: continue
        if l == '}': on = False
        def drop(why, base=None):
            for b in ([base] if base else list(pend)):
                q = pend.pop(b, None)
                if q: lost[why] += len(q); ex.append((why, os.path.basename(p), q[0][2] + 1, k + 1))
        s = l.strip()
        if not s or s.startswith('//') or s.startswith('#'): continue
        exit_ = bool(re.match(r'if \(.*\) \{.*(goto \w+|return); \}$', s)) or bool(re.match(r'if \(.*\) (goto \w+|return);$', s))
        def put(m):
            global ch
            base, lo = m[1], int(m[2] or 0); q = pend.get(base, []); n['cards'] += 1
            ok = q and all(lo <= d and d + z <= lo + 4096 for d, z, _ in q); b = max(d + z for d, z, _ in q) - lo if ok else 4096
            n['known' if ok else 'unknown'] += 1; span[min(4096, 1 << (b - 1).bit_length()) if b > 1 else 1] += 1
            if ok:
                e = None
                for d, z, _ in sorted(q):
                    if e is not None and d - e >= 128: n['known, with a hole of a line or more'] += 1; holes[os.path.basename(p)[2:10]] += 1; break
                    e = max(e or d, d + z)
            if not ok: ex.append(('unknown', os.path.basename(p), k + 1, len(q)))
            if ok and not exit_: pend.pop(base)
            if b <= A.spill: return m[0]
            tail = 'REX_CARD((u32)(%s.u32) + (u32)(%d)); /* the group\'s end */' % (base, lo + b - 1)
            if any(tail in x for x in L[k:k + 1]) or 'the group\'s end' in l: return m[0]
            n['second marks'] += 1; ch = True; return m[0] + ' ' + tail
        l2 = CARD.sub(put, l)
        if l2 != l: L[k] = l = l2
        l = SUM1.sub(r'\1.s64 = \2;', l); m = BUMP.match(l)
        if m:
            d = int(m[3]) * (1 if m[2] == '+' else -1)
            if m[1] in pend: pend[m[1]] = [(a - d, z, w) for a, z, w in pend[m[1]]]
            continue
        l = RQ.sub(r'\1.u32', BASED.sub(r'BANJO_HOT_STORE_D_\1(', l))
        for size, own, base, d in [(m[1], m[2], m[3], int(m[4])) for m in ST.finditer(l)] + [(m[1], None, m[2], int(m[3])) for m in ST2.finditer(l)] + [('V128', None, m[1], int(m[2])) for m in STV.finditer(l)] + [('WORDS', None, m[1], (int(m[2]), 4 * int(m[3]))) for m in STW.finditer(l)]:
            if size == 'WORDS': d, z = d; SZ[size] = z
            if own: continue
            if size not in SZ: n['size? ' + size] += 1; continue
            v = 'stack' if STKR.match(base) else val.get(base)
            if v == 'stack': n['stack'] += 1; continue
            if v is not None and 0x82000000 <= (v + d) & 0xFFFFFFFF < 0xA0000000: n['image data'] += 1; continue
            pend.setdefault(base, []).append((d, SZ[size], k)); n['uncarded'] += 1
        for m in STX.finditer(l):
            b = re.match(r'(?:\(u32\)\()?((?:ctx\.)?\w+)\.(?:u|s)(?:32|64)\)?,', l[m.end():]); v = b and ('stack' if STKR.match(b[1]) else val.get(b[1]))
            if v == 'stack': n['stack'] += 1
            elif v is not None and 0x82000000 <= v & 0xFFFFFFFF < 0xA0000000: n['image data'] += 1
            else: n['indexed uncarded'] += 1; ex.append(('indexed', os.path.basename(p), k + 1, 0))
        mc, ma = CONST.match(l), ADDK.match(l); new = None
        if mc: new = (mc[1], int(mc[2]))
        elif ma: v = 'stack' if STKR.match(ma[2]) else val.get(ma[2]); new = (ma[1], v if v in ('stack', None) else v + int(ma[3]))
        for m in WRITE.finditer(l):
            if m[1] in pend: drop('base written', m[1])
            val.pop(m[1], None)
        if new and new[1] is not None: val[new[0]] = new[1]
        if re.match(r'\w+:', s): val = {}
        if not exit_ and (re.match(r'\w+:', s) or re.search(r'\bgoto\b|\breturn\b|^[{}]|\{$|f_sub_|Native\(|REX_CALL|__imp', s)) and not s.startswith('if (s.Stopped'): drop('label, branch, call')
    if ch and A.write: os.makedirs(A.write + '/hot', exist_ok=True); open(A.write + ('/hot/' if hot else '/') + os.path.basename(p), 'w', encoding='utf-8', newline='\n').write('\n'.join(L))
print('card_spill: %d of %d cards got a second one at their group\'s end; stores no card follows: %s' % (n['second marks'], n['cards'], dict(lost) or 'none'))
if A.why:
    for e in ex: print(*e)
sys.stdout.flush(); sys.exit(subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'card_pages.py'), '--gen', A.gen, '--only', A.only, *(["--jobs", str(A.jobs)] if A.jobs else [])]).returncode)
