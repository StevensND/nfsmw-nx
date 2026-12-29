#!/usr/bin/env python3
"""Port 1058 (tw2de_nx and mf2_nx, 2026-12-18): return addresses no code reads, left out.

Every guest `bl` becomes `ctx.lr = <return address>;` and the call: a constant in two or three instructions, and a store. The codegen toml's
elide_lr_stores leaves them all out on an audit of the game (docs/codegen-crash-fixes.md); this is for a game that cannot have it: it leaves
out those it can prove unread (about 3 % of mf2_nx's main thread in recompiled code). A tree generated with elide_lr_stores is left as it is.

Per function a backward liveness of lr over its instructions (leaf_dead_stores' parser), with the effects of each statement in order:
  - written: `ctx.lr = ...` and __restgprlr_N, unless under a condition or behind a jump of the same instruction (kills nothing then);
  - read: any other mention of ctx.lr (mflr, unless its register is a local that nothing reads), ctx given to anything else, and every call
    that is no direct call of an unhooked function: a pointer, an import, a hook, a mid-asm hook may look at its caller's address;
  - a direct call reads lr when lr is live at that function's entry (a fixed point over the call graph; a tail call passes it on).
lr is dead at an exit unless a caller reads it after the call before writing it: checked over the whole tree, such exits are kept live.

A store found dead is taken out and its instruction gets a mark line, `//(tools/dead_lr_stores.py: 0x82001238)`: the steps behind this one see
the text they know from elide_lr_stores. Each run puts the stores back first and decides again. The step runs right after direct_calls.py, which
says which functions are hooked.

    python tools/dead_lr_stores.py --gen app/generated [--check] | --restore         RENUT_DEAD_LR_STORES=0: nothing left out
"""
import argparse
import collections
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import leaf_dead_stores as lds  # noqa: E402

ON = os.environ.get('RENUT_DEAD_LR_STORES', '1') != '0'
STORE = re.compile(r'^\tctx\.lr = (0x[0-9A-Fa-f]+);$')
MARK = re.compile(r'^\t//\(tools/dead_lr_stores\.py: (0x[0-9A-Fa-f]+)\)$')
WRITE = re.compile(r'(?<![\w.])ctx\.lr\s*=(?!=)')
MFLR_LOCAL = re.compile(r'^(r\d+)\.u64 = ctx\.lr;$')
WHOLE_CTX = re.compile(r'(?<![\w.])ctx(?![\w.])')
COPIES = re.compile(r'^(?:env = ctx;|if \(temp\.s64 != 0\) \{ ctx = env;.*)$')  # setjmp: what is dead after it is dead in the copy
UNKNOWN = ('REX_CALL_INDIRECT', 'REX_PROMOTED')
JUMPS = re.compile(r'\bgoto |\breturn;|\bswitch \(')
W, R, U, C = 'write', 'read', 'unknown call (reads)', 'call'


def dead_locals(body):
    """The locals `PPCRegister rN{}` of a body that are only assigned."""
    dead = set()
    for r in re.findall(r'^\tPPCRegister (r\d+)\{\};$', '\n'.join(body), re.M):
        name, target = re.compile(r'(?<![\w.])%s\b' % r), re.compile(r'^\t%s\.\w+ = (.*)$' % r)
        for line in body:
            if line == '\tPPCRegister %s{};' % r or line.startswith('\t//'):
                continue
            t = target.match(line)
            if name.search(t.group(1) if t else line):
                break
        else:
            dead.add(r)
    return dead


def events(line, dead, certain):
    """What one statement line does to lr, in order: (W,) / (R,) / (U,) / (C, address). certain: the line always runs."""
    text, out = line.strip(), []
    certain = certain and line.startswith('\t') and not line.startswith('\t\t') and not text.startswith(('if', 'else', '{'))
    m = WRITE.search(text)
    rest = text[:m.start()] + text[m.end():] if m else text
    if 'ctx.lr' in rest:
        local = MFLR_LOCAL.match(text)
        if not (local and local.group(1) in dead):
            out.append((R,))
    if m and certain and not out:
        out.append((W,))
    if any(u in rest for u in UNKNOWN):
        out.append((U,))
    hook = lds.HOOK_CALL.match(rest)
    if hook and hook.group(1) in (lds.MID_ASM_HOOKS or ()):
        out.append((U,))

    def call(c):
        name = c.group(1)
        if re.match(r'^__imp__sub_[0-9A-F]{8}$', name):
            out.append((C, int(name[-8:], 16)))
        elif re.match(r'^__restgprlr_\d+$', name):
            if certain:
                out.append((W,))
        elif not lds.SAVE_HELPERS.match(name):
            out.append((U,))  # (sub_X: hooked, or it may be; an import; a host function)
        return ''
    rest = lds.OTHER_CALL.sub(call, rest)
    # (a trap logs and goes on, or ends the game)
    if WHOLE_CTX.search(re.sub(r'\bppc_trap\(ctx, base\b', '', rest)) and not COPIES.match(text):
        out.append((U,))
    return out


class Function:
    def __init__(self, path, start, body):
        self.path, self.exit_live = path, False
        self.nodes = lds.parse_function(body)
        self.events, self.sites = [], {}  # sites: (node, event) -> (the instruction's comment line, the store's) in the file
        dead, at = dead_locals(body), None
        for i, line in enumerate(body):
            if lds.LABEL.match(line):
                continue
            if lds.COMMENT.match(line):
                self.events.append([])
                at, certain = i, True
                continue
            if at is None or not line.strip():
                continue
            found = events(line, dead, certain)
            if STORE.match(line) and i == at + 1 and found == [(W,)]:
                self.sites[len(self.events) - 1, len(self.events[-1])] = (start + at, start + i)
            self.events[-1] += found
            certain = certain and not JUMPS.search(line)
        if len(self.events) != len(self.nodes):
            raise ValueError('%d instructions, %d parsed' % (len(self.events), len(self.nodes)))
        self.live_in = [False] * len(self.nodes)

    def before(self, events, live, entry):
        for e in reversed(events):
            if e[0] == W:
                live = False
            else:
                live = live or e[0] != C or entry.get(e[1], True)  # (a callee that is not in the tree: read)
        return live

    def out(self, n):
        return (self.nodes[n].exit and self.exit_live) or any(self.live_in[s] for s in self.nodes[n].succ)

    def solve(self, entry):
        self.live_in = [False] * len(self.nodes)
        changed = True
        while changed:
            changed = False
            for n in range(len(self.nodes) - 1, -1, -1):
                if not self.live_in[n] and self.before(self.events[n], self.out(n), entry):
                    self.live_in[n] = changed = True
        return bool(self.nodes) and self.live_in[0]

    def after(self, n, i, entry):
        return self.before(self.events[n][i + 1:], self.out(n), entry)


def load(files):
    functions = {}
    for path, lines in files.items():
        i = 0
        while i < len(lines):
            m = lds.HEAD.match(lines[i])
            if not m:
                i += 1
                continue
            j = i + 1
            while j < len(lines) and lines[j] != '}':
                j += 1
            try:
                functions[int(m.group(1), 16)] = Function(path, i + 1, lines[i + 1:j])
            except ValueError as e:
                sys.exit('dead_lr_stores: sub_%s: %s' % (m.group(1), e))
            i = j + 1
    return functions


def solve(functions):
    """{address: lr is live at its entry}, with the exits that need it marked."""
    callers = collections.defaultdict(set)
    for a, f in functions.items():
        for e in (e for es in f.events for e in es if e[0] == C):
            callers[e[1]].add(a)
    while True:
        entry = dict.fromkeys(functions, False)
        work = collections.deque(functions)
        waiting = set(functions)
        while work:
            a = work.popleft()
            waiting.discard(a)
            if functions[a].solve(entry) and not entry[a]:
                entry[a] = True
                for c in callers[a] - waiting:
                    waiting.add(c)
                    work.append(c)
        marked = 0
        for a, f in functions.items():
            for n, es in enumerate(f.events):
                for i, e in enumerate(es):
                    if e[0] not in (U, C) or not f.after(n, i, entry):
                        continue
                    # lr is read behind this call before it is written: what the callee leaves in it (any function, for a pointer) counts
                    for g in functions.values() if e[0] == U else [functions[e[1]]] if e[1] in functions else []:
                        marked += not g.exit_live
                        g.exit_live = True
        if not marked:
            return entry
        print('dead_lr_stores: a caller reads lr behind a call: live at the exits of %d functions' % sum(f.exit_live for f in functions.values()))


def restore(lines):
    out, store = [], None
    for line in lines:
        m = MARK.match(line)
        if m:
            store = m.group(1)
            continue
        out.append(line)
        if store and lds.COMMENT.match(line):
            out.append('\tctx.lr = %s;' % store)
            store = None
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--check', action='store_true', help='count only')
    ap.add_argument('--restore', action='store_true', help='only put the stores back')
    a = ap.parse_args()
    files, before = {}, {}
    for path in sorted(glob.glob(os.path.join(a.gen, '*_recomp*.cpp'))):
        before[path] = open(path, encoding='utf-8', newline='').read()
        files[path] = restore(before[path].split('\n')) if 'dead_lr_stores.py' in before[path] else before[path].split('\n')

    def write():
        n = 0
        for path, lines in files.items():
            text = '\n'.join(lines)
            if text != before[path] and not a.check:
                n += 1
                with open(path, 'w', encoding='utf-8', newline='') as f:
                    f.write(text)
        return n
    if a.restore or not ON:
        print('dead_lr_stores: %d files restored' % write())
        return
    stores = sum(STORE.match(line) is not None for lines in files.values() for line in lines)
    calls = sum(line.startswith('\t// bl 0x') for lines in files.values() for line in lines)
    if stores * 2 < calls or not stores:
        write()
        print('dead_lr_stores: %d return addresses for %d calls (elide_lr_stores): nothing to do' % (stores, calls))
        return
    lds.load_mid_asm_hooks(a.gen)
    functions = load(files)
    entry = solve(functions)
    dead = sites = 0
    gone = collections.defaultdict(dict)
    for f in functions.values():
        for (n, i), (comment, store) in f.sites.items():
            sites += 1
            if not f.after(n, i, entry):
                dead += 1
                gone[f.path][comment] = store
    for path, at in gone.items():
        lines, out = files[path], []
        stores_at = set(at.values())
        for k, line in enumerate(lines):
            if k in at:
                out.append('\t//(tools/dead_lr_stores.py: %s)' % STORE.match(lines[at[k]]).group(1))
            if k not in stores_at:
                out.append(line)
        files[path] = out
    print('dead_lr_stores: %d functions (%d read lr as they find it), %d return addresses, %d unread and left out; %d files%s'
          % (len(functions), sum(entry.values()), sites, dead, len(gone) if a.check else write(), ' (--check: nothing written)' if a.check else ''))


if __name__ == '__main__':
    main()
