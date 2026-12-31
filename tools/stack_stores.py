#!/usr/bin/env python3
"""Game-code idea 92 (renut-ultimate, 2026-12-09; blur-nx's #215; docs/game-code-ideas.md): guest stores into the stack
through a pointer other than r1 need no store card.

tools/store_cards.py leaves the stores through r1 without a card (the stack is never vertex or index data), and those
through a register set from r1 on the same straight line or once in the prologue (a frame pointer). A pointer into the
stack also arrives as an argument (a caller's `addi r3,r1,80` before `bl`: an output struct, a temporary vector) or
is made before a label (a loop over a stack array): those stores kept their cards, a check at each and, between two
stores to one heap page, a card run switched away and back. This step finds them with a whole-program analysis and
marks their base `REX_SD(ctx.r3.u32)` (the pch defines it as its argument); store_cards.py takes such a base as the
stack.

The analysis (forward, must): a register is stack-derived (SD) where it holds r1 plus constants: r1 itself, `addi` or
`mr` from an SD register, the base of an update store or load whose base was SD; and an argument register r3-r10 at a
function's entry when every call of that function is a direct (or tail) call of the generated code that passes an SD
value there. That last part is a greatest fixpoint over the call graph: a function whose address is taken (a data
word, a lis pair, a promoted target, an app source naming it, the entry point) or that a hook or an unknown caller
can reach has no SD argument. A call kills r0 and r3-r12 (the callee may change them); r14-r31 and r1 survive it (the
generator keeps the non-volatile registers as locals; r1 by the convention its r1 proofs check). Any other write of a
register ends its SD state; a join keeps what holds on every way in. Only D-form stores (`stw rS,d(rA)`) whose
statement still names rA as its base are marked. Exact: a stack address is a stack address (Renut's views never hold
the guest stack); a store the analysis is unsure of keeps its card.

Runs before tools/r1_preserve.py and tools/reg_liveness.py (their outputs are stamped with the tree's text). --restore
(the restore phase of tools/post_codegen.py) takes the marks out. RENUT_STACK_STORES=0: no marks.

    python tools/stack_stores.py --gen app/generated [--image out/renut_image.bin] [--restore] [--check]
"""
import argparse
import collections
import glob
import os
import re
import sys

sys.dont_write_bytecode = True
TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)

ON = os.environ.get('RENUT_STACK_STORES', '1') != '0'
VOLATILE = (1 << 0) | sum(1 << n for n in range(3, 13))
ARGS = sum(1 << n for n in range(3, 11))
STORE_MN = re.compile(r'^(?:stb|sth|stw|std|stfs|stfd|sthbrx|stwbrx|stdbrx)u?$')
LOAD_UPDATE = re.compile(r'^(?:lbz|lhz|lha|lwz|lwa|ld|lfs|lfd)u$')
ADDR = re.compile(r'^(-?\w*)\((r\d+)\)$')
MARK = re.compile(r'\bREX_SD\(((?:ctx\.)?r\d+\.u32)\)')
STATEMENT = re.compile(r'\b(REX_STORE_D_(?:U8|U16|U32|U64|F32ANY|F64ANY|F32|F64|F32BE|F64BE))\(((?:ctx\.)?r(\d+)\.u32), ')
MARKER = '// renut-ultimate: stores into the stack through a pointer other than r1 (tools/stack_stores.py, game-code idea 92)'
MACROS = MARKER + '\n#ifndef REX_SD\n#define REX_SD(base) base\n#endif\n'


def reg(op):
    m = re.fullmatch(r'r(\d+)', op.strip())
    return int(m.group(1)) if m else None


def analyse(gen, image):
    """{function address: {instruction index of an SD store}} and the number of functions with an SD argument."""
    import dead_ctx_defs as dcd
    import leaf_dead_stores as lds
    import reg_liveness as rl
    rl._ns['MID_ASM_HOOKS'] = lds.load_mid_asm_hooks(gen)
    named = dcd.named_functions(gen)
    hooked_named = dcd.hooked_names(set(named))
    bodies = dcd.all_functions(gen, named)
    taken = lds.address_taken(gen, image, set(bodies), bodies)
    parsed, insns = {}, {}
    for addr, (_, lines) in bodies.items():
        nodes = rl.parse_function(lines)
        dcd.fix_named_calls(nodes, dcd.chunks_of(lines), named, hooked_named)
        parsed[addr] = nodes
        ins = []
        for line in lines:
            c = lds.COMMENT.match(line) if line.startswith('\t// ') else None
            if c:
                ops = [o.strip() for o in c.group(2).split(',')] if c.group(2).strip() else []
                ins.append((c.group(1).rstrip('.').rstrip('+-'), ops))
        insns[addr] = ins
    sites = collections.defaultdict(list)  # callee -> [(caller, node index, known)]
    for addr, nodes in parsed.items():
        for k, node in enumerate(nodes):
            if node.call:
                sites[node.call[0]].append((addr, k, node.call[1]))
            for t, kn in node.extra:
                sites[t].append((addr, k, kn))
    eligible = {a for a in parsed if a not in taken and sites.get(a) and all(kn for _, _, kn in sites[a])}
    callees = collections.defaultdict(set)
    for g in eligible:
        for caller, _, _ in sites[g]:
            callees[caller].add(g)

    def step(node, mn, ops):
        """What an instruction does to the SD mask: (kept, source, gives, kept after): sd & kept, with `gives` when sd has the
        bit `source`, & kept after. Port 1045 (gracemeria-nx): worked out once an instruction, not in every round."""
        source = gives = 0
        after = -1
        rd = reg(ops[0]) if ops else None
        if mn == 'addi' and len(ops) == 3 and rd is not None:
            ra = reg(ops[1])
            if ra:
                source, gives = 1 << ra, 1 << rd
        elif mn == 'mr' and len(ops) == 2 and rd is not None:
            rs = reg(ops[1])
            if rs is not None:
                source, gives = 1 << rs, 1 << rd
        elif (STORE_MN.match(mn) and mn.endswith('u')) or LOAD_UPDATE.match(mn):
            m = ADDR.match(ops[1]) if len(ops) == 2 else None
            if m:
                source = gives = 1 << int(m.group(2)[1:])  # the updated base: still r1 plus a constant
            if LOAD_UPDATE.match(mn) and rd is not None:
                after = ~(1 << rd)
        if node.call or node.indirect or node.extra or getattr(node, 'hook', False):
            after &= ~VOLATILE
        return ~(node.defn & 0xFFFFFFFF), source, gives, after

    steps = {}

    def flow(addr, sdarg):
        """The SD mask before each instruction (None: not reached)."""
        nodes, ins = parsed[addr], insns[addr]
        n = len(nodes)
        state, out = [None] * n, [None] * n
        if not n or len(ins) != n:
            return state  # (the comments and the nodes disagree: nothing is known)
        preds = collections.defaultdict(list)
        for i, node in enumerate(nodes):
            for s in node.succ:
                preds[s].append(i)
        if addr not in steps:
            steps[addr] = [step(node, *x) for node, x in zip(nodes, ins)]
        todo = steps[addr]
        entry = (1 << 1) | sdarg.get(addr, 0)
        changed = True
        while changed:
            changed = False
            for i in range(n):
                ins_in = [out[p] for p in preds[i] if out[p] is not None]
                if i == 0:
                    ins_in.append(entry)
                if not ins_in:
                    continue
                sd = ins_in[0]
                for x in ins_in[1:]:
                    sd &= x
                if state[i] != sd:
                    state[i] = sd
                    changed = True
                kept, source, gives, after = todo[i]
                new = sd & kept
                if sd & source:
                    new |= gives
                new &= after
                if out[i] != new:
                    out[i] = new
                    changed = True
        return state

    sdarg = {a: ARGS for a in eligible}
    states = {}
    work = set(parsed)
    while True:
        for a in work:
            states[a] = flow(a, sdarg)
        new = {}
        for g in eligible:
            m = ARGS
            for caller, k, _ in sites[g]:
                st = states[caller][k] if k < len(states[caller]) else None
                m &= st if st is not None else 0
            new[g] = m & ARGS
        changed_fns = {g for g in eligible if new[g] != sdarg[g]}
        if not changed_fns:
            break
        sdarg = new
        work = changed_fns  # a function's flow depends only on its own SD arguments
    marks = {}
    for addr, ins in insns.items():
        st = states.get(addr) or []
        for i, (mn, ops) in enumerate(ins):
            if not STORE_MN.match(mn) or len(ops) != 2 or i >= len(st) or st[i] is None:
                continue
            m = ADDR.match(ops[1])
            if not m:
                continue
            b = int(m.group(2)[1:])
            if b in (0, 1) or not st[i] >> b & 1:
                continue
            marks.setdefault(addr, set()).add(i)
    return marks, sum(1 for v in sdarg.values() if v), bodies


def mark_lines(lines, sd):
    """Mark the store statements of one function body (lines between its head and its closing brace) whose
    instruction index is in sd. Returns the number marked."""
    import leaf_dead_stores as lds
    n = 0
    k = -1
    want = None
    for j, line in enumerate(lines):
        c = lds.COMMENT.match(line)
        if c:
            k += 1
            want = None
            if k in sd:
                ops = [o.strip() for o in c.group(2).split(',')]
                m = ADDR.match(ops[1]) if len(ops) == 2 else None
                want = m.group(2)[1:] if m else None
            continue
        if want is None:
            continue
        s = STATEMENT.search(line)
        if s and s.group(3) == want:
            lines[j] = line[:s.start(2)] + 'REX_SD(' + s.group(2) + ')' + line[s.end(2):]
            n += 1
            want = None
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--image', default=os.path.join(ROOT, 'out', 'renut_image.bin'))
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')) + glob.glob(os.path.join(a.gen, 'hot', '*.h')))
    pchs = glob.glob(os.path.join(a.gen, '*_pch.h'))
    if not files or len(pchs) != 1:
        sys.exit('ERROR (post-codegen patch): stack_stores: no generated files or no single *_pch.h in %s' % a.gen)
    restored = 0
    for path in files:
        text = open(path, encoding='utf-8').read()
        if 'REX_SD(' not in text:
            continue
        new = MARK.sub(r'\1', text)
        if new != text:
            restored += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='\n').write(new)
    if a.restore or not ON:
        print('stack_stores: marks taken out of %d files%s' % (restored, '' if ON else ' (game-code idea 92: OFF)'))
        return
    import dead_ctx_defs as dcd
    marks, n_args, bodies = analyse(a.gen, a.image)
    by_file = collections.defaultdict(list)
    for addr, (path, _) in bodies.items():
        if addr in marks:
            by_file[path].append(addr)
    total = 0
    for path, addrs in by_file.items():
        lines = open(path, encoding='utf-8').read().split('\n')
        heads = {}
        for j, line in enumerate(lines):
            m = dcd.NAMED_HEAD.match(line)
            if m:
                heads[m.group(1)] = j
        names = {}
        named = None
        for addr in addrs:
            name = 'sub_%08X' % addr
            if name not in heads:
                if named is None:
                    named = {v: k for k, v in dcd.named_functions(a.gen).items()}
                name = named.get(addr)
            j = heads.get(name)
            if j is None:
                continue
            end = j + 1
            while end < len(lines) and lines[end] != '}':
                end += 1
            body = lines[j + 1:end]
            total += mark_lines(body, marks[addr])
            lines[j + 1:end] = body
        if not a.check:
            open(path, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines))
    pch = pchs[0]
    text = open(pch, encoding='utf-8').read()
    if MARKER not in text and not a.check:
        anchor = '#define REX_MEMORY_SIZE'
        if anchor not in text:
            sys.exit('ERROR (post-codegen patch): stack_stores: no %s in %s' % (anchor, pch))
        open(pch, 'w', encoding='utf-8', newline='\n').write(text.replace(anchor, MACROS + anchor, 1))
    print('stack_stores%s: %d stores into the stack through a pointer other than r1 marked (%d functions with an argument '
          'every caller points into its stack; game-code idea 92)' % (' (check only)' if a.check else '', total, n_args))


if __name__ == '__main__':
    main()
