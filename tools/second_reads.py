#!/usr/bin/env python3
"""Port 1037 (clos2-nx, iqbalriz's Dragon Age II, 2026-12-26; its tools/volatile_rereads.py, with a form of our own): the guest's
second read of a word stays a read.

tools/pch_no_volatile.py makes guest loads plain, and tools/loop_barriers.py keeps a loop from reusing a load of the turn before.
What was left: two loads of one word inside ONE turn, which the host's compiler merges. The game's own compiler merges them too,
so where its code reads a word again with no call and no store through another pointer in between, the word was volatile and
another thread writes it. Dragon Age II's render job (sub_825513F8) ends with

    if (count > 0) {draw; continue;}        // lwz r11,0(r29)
    if (!frame_finished) continue;          // lbz r11,36(r31)
    if (count > 0) continue;                // lwz r11,0(r29), once more

and both hosts tested the first count again. A command added between the two reads was left over, the next frame ran one command
too many and drew with an object freed since: a crash, or a render thread that never came back, after one to ten minutes.

The rule: a load `op rX,D(rB)` or `opx rX,rA,rB` that may follow the same load (the same instruction, address registers unchanged)
with no call, fence, atomic or loop barrier in between, and no store through another register, is a second read. Forward over the
function's labels and gotos; never along a backward one (that is loop_barriers.py's). Integer loads only. Never the stack: r1, a
register that holds an address made from r1 on every way here (`addi r31,r1,80`), and r13, the thread's own block.

The form: that one load through a volatile pointer (REX_LOAD_D_U32 -> REX_LOADV_D_U32). The peer put REX_LOOP_BARRIER() in front:
right as well, but every other guest value the compiler held, the stack slots' too, was read again behind it, and the steps that
follow had an unknown statement in the middle of a block. Here nothing else changes: the same instructions, one load more, the one
the 360 made. Beautiful Katamari, counted on its finished tree: 10,958 of its 321,483 integer loads, 485 of them in its 1,818 hot
functions.

The order (--order FILE, app/config/guest_order.txt, a game's own list; none: nothing). The 360's cores run in order, the A57 does
not, and no compiler form changes that. A line names an instruction in front of which the PowerPC's lwsync goes
(REX_GUEST_LWSYNC(): `dmb ishld` + `dmb ishst` on AArch64, nothing on x86). A line that matches nothing stops the run.

    825513F8 2 lwz r11,0(r29)      # the function, which one of the instructions with this text (from 1), the text
    825513F8 1 lwz r10,4(r29) @sync   # the PowerPC's sync there: `dmb ish`

@sync (port 2053, brazuca-nx's job library, xsaja, 2026-12-28) is for a store that has to be seen before a later load is made: lwsync leaves
that pair free. One thread puts a job on a list and then looks for sleeping workers; a worker notes that it sleeps and then looks at the list
once more. Without it both looks can come before both stores: nobody wakes for the job. A game that races in many such places: CMake
RENUT_GUEST_CAS_FIXED=OFF with blur_guest_cas_relaxed = false and banjo_cpu_guest_cas_no_barrier = false gives every compare-and-swap,
sum and exchange of the game a full order.

  python tools/second_reads.py --gen app/generated [--order FILE] [--check] [--restore]

Run right before the liveness and the copies (tools/post_codegen.py), so that the steps before it see the text they know and the
copies take the form. Takes its own work back out first. RENUT_SECOND_READS=0: only the order list. -DREX_SECOND_READS_OFF: the
plain loads. Test: tools/tests/second_reads_test.py.
"""
import argparse
import collections
import glob
import os
import re
import sys

FUNC = re.compile(r'^DEFINE_REX_FUNC\((\w+)\) \{')
LABEL = re.compile(r'^(loc_[0-9A-F]{8}):')
GOTO = re.compile(r'\bgoto (loc_[0-9A-F]{8});')
ONLY_GOTO = re.compile(r'^\s*goto loc_[0-9A-F]{8};')
RETURN = re.compile(r'^\s*(?:\{ .*)?return\b')
INSN = re.compile(r'^\t// ([a-z][\w.]*)(?:\s+(.*?))?\s*$')
D_FORM = re.compile(r'^(-?\d+)\((r\d+)\)$')
REGISTER = re.compile(r'^r\d+$')
LOADS = {'lbz', 'lhz', 'lha', 'lwz', 'lwa', 'ld'}
LOADS_X = {'lbzx', 'lhzx', 'lhax', 'lwzx', 'lwax', 'ldx'}
BRANCH = re.compile(r'^b(?:eq|ne|lt|gt|le|ge|so|ns|un|nu|dnz|dz)')
SYNC = {'sync', 'lwsync', 'eieio', 'isync', 'lwarx', 'ldarx', 'stwcx.', 'stdcx.', 'mtmsrd', 'mtmsr', 'sc', 'dcbz', 'dcbz128', 'dcbzl',
        'bl', 'bla', 'bctrl', 'bctr', 'blr'}
NO_DEST = re.compile(r'^(?:cmp|fcmp|vcmp|b|tw|td|dcb|icb|mt|cr|nop)')
STATEMENT_KILL = re.compile(r'\(ctx, base[,)]|REX_CALL_INDIRECT_|REX_GUEST_CAS|__sync_|atomic_|REX_LOOP_BARRIER|REX_GUEST_(?:LW|EIE|S)')
VOLATILE_REGS = frozenset('r%d' % n for n in [0] + list(range(2, 14)))  # what a call can change
QUICK = re.compile(r'^\t// ((?:lbz|lhz|lha|lwz|lwa|ld)x?) r\d+,(\S+)\s*$', re.M)

ONE_LOAD = re.compile(r'\bREX_LOAD_((?:D_)?U(?:8|16|32|64))\(')
OURS = re.compile(r'\bREX_LOADV_((?:D_)?U(?:8|16|32|64))\(')
# A line of its own above our fence. No space after the slashes: `// x` is a guest instruction to the readers of the tree, and one
# they do not know "reads every register" (tools/leaf_dead_stores.py and all that build on it).
MARK = '\t//(tools/second_reads.py)'
FENCE = '\tREX_GUEST_LWSYNC();'
FULL = '\tREX_GUEST_SYNC();'  # port 2053 (@sync)

MARKER = '// renut-ultimate: the second reads of a word (tools/second_reads.py, port 1037)\n'
END = '// (end of tools/second_reads.py)\n'
MACROS = MARKER + '''#if defined(REX_SECOND_READS_OFF)
#define REX_LOADV_U8(x) REX_LOAD_U8(x)
#define REX_LOADV_U16(x) REX_LOAD_U16(x)
#define REX_LOADV_U32(x) REX_LOAD_U32(x)
#define REX_LOADV_U64(x) REX_LOAD_U64(x)
#define REX_LOADV_D_U8(r, d) REX_LOAD_D_U8(r, d)
#define REX_LOADV_D_U16(r, d) REX_LOAD_D_U16(r, d)
#define REX_LOADV_D_U32(r, d) REX_LOAD_D_U32(r, d)
#define REX_LOADV_D_U64(r, d) REX_LOAD_D_U64(r, d)
#else
#define REX_LOADV_U8(x) (*(const volatile u8*)REX_RAW_ADDR(x))
#define REX_LOADV_U16(x) __builtin_bswap16(*(const volatile u16*)REX_RAW_ADDR(x))
#define REX_LOADV_U32(x) __builtin_bswap32(*(const volatile u32*)REX_RAW_ADDR(x))
#define REX_LOADV_U64(x) __builtin_bswap64(*(const volatile u64*)REX_RAW_ADDR(x))
#if defined(REX_ADDR_D)  // (the address the plain D-form load makes)
#define REX_LOADV_D_U8(r, d) (*(const volatile u8*)REX_ADDR_D(r, d))
#define REX_LOADV_D_U16(r, d) __builtin_bswap16(*(const volatile u16*)REX_ADDR_D(r, d))
#define REX_LOADV_D_U32(r, d) __builtin_bswap32(*(const volatile u32*)REX_ADDR_D(r, d))
#define REX_LOADV_D_U64(r, d) __builtin_bswap64(*(const volatile u64*)REX_ADDR_D(r, d))
#else
#define REX_LOADV_D_U8(r, d) REX_LOADV_U8((u32)(r) + (d))
#define REX_LOADV_D_U16(r, d) REX_LOADV_U16((u32)(r) + (d))
#define REX_LOADV_D_U32(r, d) REX_LOADV_U32((u32)(r) + (d))
#define REX_LOADV_D_U64(r, d) REX_LOADV_U64((u32)(r) + (d))
#endif
#endif
''' + END


def second_reads(body):
    """The indices of the lines of one function that are the comment of a guest load the function may have made before."""
    # state: the loads that MAY have been made on the way here, and the registers that hold a stack address on EVERY way here
    waiting = {}  # label -> (loads, stack registers) of the forward gotos to it
    seen, stack, live = set(), {'r1'}, True
    out = []

    def merge(label):
        nonlocal seen, stack, live
        states = ([(seen, stack)] if live else []) + waiting.pop(label, [])
        if not states:  # reached by a backward goto only: nothing known (loop_barriers.py's label)
            seen, stack = set(), {'r1'}
        else:
            seen = set().union(*[s for s, _ in states])
            stack = set.intersection(*[t for _, t in states])
        live = True

    # A label some later goto jumps back to: the registers may hold anything the loop left in them.
    at = {m.group(1): i for i, l in enumerate(body) for m in [LABEL.match(l)] if m}
    loops = {t for i, l in enumerate(body) if 'goto ' in l for t in GOTO.findall(l) if at.get(t, len(body)) <= i}

    def write(reg):
        nonlocal seen
        seen = {k for k in seen if reg not in k[1]}
        stack.discard(reg)

    for i, line in enumerate(body):
        m = LABEL.match(line)
        if m:
            merge(m.group(1))
            if m.group(1) in loops:
                stack = {'r1'}
            continue
        m = INSN.match(line)
        if m:
            op, args = m.group(1), (m.group(2) or '').replace(' ', '')
            parts = args.split(',')
            key = None
            if op in LOADS and len(parts) == 2:
                g = D_FORM.match(parts[1])
                key = (op + ' ' + g.group(1), (g.group(2),)) if g else None
            elif op in LOADS_X and len(parts) == 3 and all(REGISTER.match(p) for p in parts):
                key = (op, tuple(parts[1:]))
            if key:
                if not any(r in stack or r == 'r13' for r in key[1]):
                    if key in seen:
                        out.append(i)
                    else:
                        seen = seen | {key}
                write(parts[0])
                continue
            if op in SYNC or op.endswith('lrl') or op.endswith('ctrl'):
                seen = set()
                if op.startswith('b') and op not in ('blr', 'bctr'):
                    stack -= VOLATILE_REGS
            elif op.startswith('st'):
                g = re.search(r'\((r\d+)\)$', args)
                base = g.group(1) if g else None  # (an indexed store may reach anything)
                # Through another register it may write any word: the host's compiler reads again by itself.
                seen = {k for k in seen if k[1] == (base,)} if base else set()
                if g and op.endswith('u'):  # an update form writes its base (r1 itself stays the stack)
                    if base != 'r1':
                        write(base)
                elif op.endswith('ux') and len(parts) == 3:
                    write(parts[1]) if parts[1] != 'r1' else None
            elif not BRANCH.match(op) and op != 'b' and not NO_DEST.match(op):
                was = set(stack)
                if REGISTER.match(parts[0]) and parts[0] != 'r1':
                    write(parts[0])
                    if (op == 'addi' and len(parts) == 3 and parts[1] in was) or (op == 'mr' and len(parts) == 2 and parts[1] in was):
                        stack.add(parts[0])
                g = re.search(r'\((r\d+)\)$', args)
                if g and op.endswith('u') and g.group(1) != 'r1':  # an update form writes its base too
                    write(g.group(1))
                elif op.endswith('ux') and len(parts) == 3 and parts[1] != 'r1':
                    write(parts[1])
            continue
        if line.lstrip().startswith('//'):
            continue
        if STATEMENT_KILL.search(line):
            seen = set()
            stack -= VOLATILE_REGS
        if 'goto ' in line:
            for target in GOTO.findall(line):
                waiting.setdefault(target, []).append((set(seen), set(stack)))
        if ONLY_GOTO.match(line) or RETURN.match(line):
            live, seen = False, set()
    return out


def rewrite(body, done):
    """The body with its second reads through REX_LOADV_*. A load another step has turned into something else (a constant of the
    read-only data, a value forwarded across a call) stays as it is: done['left'] counts them."""
    quick = collections.Counter(QUICK.findall('\n'.join(body)))
    if not quick or max(quick.values()) < 2:
        return body
    body = list(body)
    for i in second_reads(body):
        end = next((k for k in range(i + 1, len(body)) if INSN.match(body[k]) or LABEL.match(body[k])), len(body))
        sites = [k for k in range(i + 1, end) if ONE_LOAD.search(body[k])]
        if len(sites) == 1 and len(ONE_LOAD.findall(body[sites[0]])) == 1:
            body[sites[0]] = ONE_LOAD.sub(r'REX_LOADV_\1(', body[sites[0]])
            done['loads'] += 1
        else:
            done['left'] += 1
    return body


def restore(lines):
    out = []
    for k, l in enumerate(lines):
        if l == MARK or (l in (FENCE, FULL) and k and lines[k - 1] == MARK):
            continue
        out.append(OURS.sub(r'REX_LOAD_\1(', l) if 'REX_LOADV_' in l else l)
    return out


def read_order(path):
    order = collections.defaultdict(list)
    if path and os.path.exists(path):
        for n, line in enumerate(open(path, encoding='utf-8'), 1):
            line = line.split('#')[0].strip()
            if not line:
                continue
            m = re.match(r'^(?:sub_)?([0-9A-Fa-f]{8})\s+([1-9]\d*)\s+(\S.*)$', line)
            if not m:
                sys.exit('second_reads: %s:%d: not a line of the order list: %s' % (os.path.basename(path), n, line))
            order['sub_' + m.group(1).upper()].append((int(m.group(2)), re.sub(r'\s+', ' ', m.group(3).strip())))
    return order


def fences(name, body, wanted):
    """The body with the lwsync (@sync: the sync) of each of `wanted` ((which, text) of this function) in front of its instruction."""
    count, out, todo = collections.Counter(), [], {}
    for n, text in wanted:
        full = text.endswith(' @sync')
        at = (n, text[:-6].rstrip() if full else text)
        todo[at] = FULL if full else todo.get(at, FENCE)
    for line in body:
        m = INSN.match(line)
        if m:
            text = re.sub(r'\s+', ' ', line[4:].strip())
            count[text] += 1
            if (count[text], text) in todo:
                out += [MARK, todo.pop((count[text], text))]
        out.append(line)
    if todo:
        sys.exit('second_reads: %s has no %s (app/config/guest_order.txt)' % (name, ', '.join('%s #%d' % (t, n) for n, t in sorted(todo))))
    return out


def file_text(text, on, order, done):
    lines = text.split('\n')
    if 'REX_LOADV_' in text or MARK in text:
        lines = restore(lines)
    if not on and not order:
        return '\n'.join(lines)
    out, i = [], 0
    while i < len(lines):
        m = FUNC.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        end = next((k for k in range(i, len(lines)) if lines[k] == '}'), len(lines) - 1)
        body = lines[i:end + 1]
        if on:
            before = done['loads']
            body = rewrite(body, done)
            done['functions'] += done['loads'] > before
        if m.group(1) in order:
            body = fences(m.group(1), body, order[m.group(1)])
            done['fences'] += len(set(order[m.group(1)]))
        out += body
        i = end + 1
    return '\n'.join(out)


def put_macros(gen, check):
    names = [n for n in os.listdir(gen) if n.endswith('_pch.h')]
    if len(names) != 1:
        sys.exit('second_reads: no single *_pch.h in %s' % gen)
    path = os.path.join(gen, names[0])
    text = open(path, encoding='utf-8', newline='').read()
    new = text
    if MARKER in new:
        a = new.index(MARKER)
        new = new[:a] + new[new.index(END, a) + len(END):]
    at = new.find('#define REX_STORE_D_U64(r, d, y) (*(')  # the last line of the generator's own access macros
    at = new.find('#endif\n', at) if at >= 0 else -1
    if at < 0 or '#define REX_RAW_ADDR(' not in new:
        sys.exit('second_reads: %s does not define the plain loads the way this step knows' % names[0])
    at += len('#endif\n')
    new = new[:at] + MACROS + new[at:]
    if new != text and not check:
        open(path, 'w', encoding='utf-8', newline='').write(new)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--order', default='')
    ap.add_argument('--check', action='store_true', help='count only')
    ap.add_argument('--restore', action='store_true')
    a = ap.parse_args()
    order = {} if a.restore else read_order(a.order)
    on = os.environ.get('RENUT_SECOND_READS', '1') != '0' and not a.restore
    done, files, met = collections.Counter(), 0, set()
    paths = sorted(p for p in glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')))
    for path in paths:
        text = open(path, encoding='utf-8', newline='').read()
        met |= {n for n in order if 'DEFINE_REX_FUNC(%s)' % n in text}
        new = file_text(text, on, {n: v for n, v in order.items() if n in met}, done)
        if new != text:
            files += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='').write(new)
    if set(order) - met:
        sys.exit('second_reads: app/config/guest_order.txt names functions this tree does not have: %s' % ', '.join(sorted(set(order) - met)))
    if on or order:
        put_macros(a.gen, a.check)
    if a.restore:
        print('second_reads --restore: %d files' % files)
    else:
        print('second_reads: %d second reads of a word in %d functions stay reads (%d more had become something else before); %d places '
              'with the PowerPC\'s lwsync; %d files %s' % (done['loads'], done['functions'], done['left'], done['fences'], files,
                                                            'would change' if a.check else 'changed'))


if __name__ == '__main__':
    main()
