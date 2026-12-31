"""Game-code idea 16 (renut-ultimate, 2026-12-09; docs/game-code-ideas.md): store-card runs in the generated tree.

Every guest store outside the stack marks its page's card (tools/store_cards.py). In the copies a function keeps the
page of its current run of stores in a local and marks a page only when the run moves to another one, and the pending
page at every point another thread can be told about the stores (port 74, sasrt-nx's idea 39;
app/src/cpu/banjo_hot_card_runs.h). The generated functions that have no copy marked at every store: the page test,
a load of the card and its branch. This step gives them the copies' runs.

Per generated function with at least two carded stores (and no memory-mapped access, setjmp or longjmp):
  - the function is put between `#pragma push_macro` / `pop_macro` of REX_CARD and REX_GUEST_CAS_C, which are
    redefined in between as the run forms (REX_CARD_RUN_G: a compare with the run's page, the mark only when it moves;
    REX_GUEST_CAS_RUN_G: the run flushed and the CAS's own page marked, as the copies do), so the store macros of the
    pch (REX_STORE_*_C, REX_STVLX_C ...) take them without a change;
  - REX_CARD_RUN_DECL_G after REX_FUNC_PROLOGUE() declares the run (page 0: none);
  - every statement that can tell another thread about the stores, or leaves the function, is wrapped as
    `{ REX_CARD_FLUSH_G(); <statement> }`: a return, a call (a generated function, an import, a hook, an indirect or
    promoted call), a fence, a trap. A statement this step cannot wrap with certainty leaves the whole function as it
    was.
The rule is the copies': every store's page is marked before the function's next synchronisation, which is what
Renut's cached copies need (it checks the cards at a kick, which the game reaches through a call).
The macros (tools/store_cards.py's pch block) make it all nothing unless REX_CARD_VIEWS_ONLY marks and
RENUT_GEN_CARD_RUNS_OFF is not defined (CMake RENUT_GEN_CARD_RUNS=OFF). RENUT_GEN_CARD_RUNS=0 at post-codegen: not
written. Run last of the late steps; --restore (run first) takes every line and wrap of this step out again.

    python tools/gen_card_runs.py --gen app/generated [--restore] [--check]
"""
import argparse
import glob
import os
import re
import sys

ON = os.environ.get('RENUT_GEN_CARD_RUNS', '1') != '0'
# game-code idea 73: blur-nx's CG-11 rule for the generated tree: no flush before a direct call whose callee's tree
# cannot tell another thread about stores. RENUT_GEN_CARD_RUNS_CALL_SYNCS=0: every call flushes.
CALL_SYNCS = os.environ.get('RENUT_GEN_CARD_RUNS_CALL_SYNCS', '1') != '0'
# game-code idea 75: a function with one carded store inside a loop takes the runs too (its store runs many times).
LOOP_ONE = os.environ.get('RENUT_GEN_CARD_RUNS_LOOP_ONE', '1') != '0'
# A direct call of a guest function: (__imp__)sub_X(ctx, base), REX_INL(sub_X)(ctx, base), inl_sub_X(ctx, base).
CALLEE = re.compile(r'\b(__imp__)?(sub_[0-9A-F]{8})\(ctx, base\)|\bREX_INL\((sub_[0-9A-F]{8})\)\(ctx, base\)|'
                    r'\binl_(sub_[0-9A-F]{8})\(ctx, base\)')
# 2026-12-28: a call of a guest function that has a name of its own (a port's functions toml: banjo-nx names 4,433), not the register save
# and restore stubs. Neither of the lists below knew it: such a call stood without its flush, and its caller counted as quiet.
NAMED = r'\b(?!sub_[0-9A-F]{8}\(|inl_sub_|__imp__|__save|__rest)[A-Za-z_]\w*\(ctx, base\)'
# What can tell another thread about stores in a function's own body (its direct calls are followed).
SYNC_BODY = re.compile(r'\bREX_GUEST_(?:SYNC|LWSYNC|EIEIO|CAS\w*)\(|atomic_thread_fence|\bREX_CALL_INDIRECT|\bREX_PROMOTED|'
                       r'\bppc_trap\(|\bREX_TRAP|__builtin_trap|\bREX_UNIMPLEMENTED\b|ExecuteTrap|\bREX_KERNEL|\bREX_HOST|'
                       r'setjmp|longjmp|\bREX_MM_|\breserved\b|' + NAMED)
# renut-ultimate (2026-12-10, game-code idea 141; docs/game-code-ideas.md): an import call synchronises unless
# tools/localize_native.py's NO_FLUSH_IMPORTS (game-code idea 140: TLS, IRQL, the acquire sides, the status and
# string helpers) names it: such a call is no flush point in a generated function's run, and a function whose tree
# makes only such calls is quiet (idea 73). One list for both tools. RENUT_GEN_CARD_NO_FLUSH_IMPORTS=0: every import.
NO_FLUSH_IMPORTS_ON = os.environ.get('RENUT_GEN_CARD_NO_FLUSH_IMPORTS', '1') != '0'
IMPORT_NAME = re.compile(r'\b__imp__(?!sub_)(\w+)\(')
_no_flush = None


def no_flush_imports():
    global _no_flush
    if _no_flush is None:
        _no_flush = frozenset()
        if NO_FLUSH_IMPORTS_ON:
            try:
                import localize_native
                _no_flush = localize_native.NO_FLUSH_IMPORTS if localize_native.NO_FLUSH_IMPORTS_ON else frozenset()
            except Exception as e:  # (the list unknown: every import synchronises, as before)
                print('gen_card_runs: no NO_FLUSH_IMPORTS (%s): every import a flush point' % e)
    return _no_flush


def syncing_imports(line):
    # (idea 141) does the line call an import that can synchronise?
    return any(n not in no_flush_imports() for n in IMPORT_NAME.findall(line))
MARK = '  // game-code idea 16 (tools/gen_card_runs.py)'
FLUSH = 'REX_CARD_FLUSH_G(); '
WRAP_OPEN = '{ ' + FLUSH
# game-code idea 85: and tools/inline_leaves.py's leaf copies (`static inline void inl_sub_X(...)`, the leaf's own text):
# a leaf with two carded stores gets its own run, flushed at its returns, also where GCC inlines it into a caller.
# RENUT_GEN_CARD_RUNS_LEAVES=0: the leaf copies as before.
LEAVES = os.environ.get('RENUT_GEN_CARD_RUNS_LEAVES', '1') != '0'
FUNC = re.compile(r'^(?:(?:DEFINE_REX_FUNC|PPC_FUNC_IMPL)\((?:__imp__)?(sub_[0-9A-F]{8})\) \{|'
                  r'static inline void inl_(sub_[0-9A-F]{8})\(PPCContext& __restrict ctx, uint8_t\* base\) \{)$'
                  if LEAVES else r'^(?:DEFINE_REX_FUNC|PPC_FUNC_IMPL)\((?:__imp__)?(sub_[0-9A-F]{8})\) \{$')
PROLOGUE = re.compile(r'^\tREX_FUNC_PROLOGUE\(\);')
CARDED = re.compile(r'\bREX_CARD\(|\bREX_STORE_(?:D_)?(?:U(?:8|16|32|64)|F64BE|F32BE)_C\(|\bREX_STV[LR]X_C\(')  # (F64BE: idea 86)
SKIP = re.compile(r'\bREX_MM_|setjmp|longjmp|REX_CARD_RUN_|rex_card_run')
# What leaves the function or can tell another thread about stores: the statement that starts with it is wrapped.
# (REX_MUSTTAIL return sub_X(ctx, base): tools/tail_calls.py's guaranteed tail call, wrapped whole; REX_INL / inl_sub_X:
# tools/inline_leaves.py's leaf calls, a leaf can be a fence; REX_MEMSET_CONST / REX_MEMCPY_CONST: tools/inline_memcalls.py's
# inline forms, whose fallback call is their argument: the statement wrapped whole.)
SYNC = re.compile(r'\bREX_MUSTTAIL\b|\bREX_INL\w*\(|\binl_sub_[0-9A-F]{8}\(|\bREX_MEM(?:SET|CPY)_CONST\(|'
                  r'\breturn\b|\b(?:__imp__)?sub_[0-9A-F]{8}\(|\b__imp__\w+\(|\bREX_CALL_INDIRECT\w*\(|'
                  r'\bREX_GUEST_(?:SYNC|LWSYNC|EIEIO)\(|(?:\bstd::)?\batomic_thread_fence\b|\bppc_trap\(|\bREX_TRAP\w*\(|'
                  r'__builtin_trap|\bREX_UNIMPLEMENTED\b|ExecuteTrap|\bREX_KERNEL\w*\(|\bREX_HOST\w*\(|' + NAMED)
# a sync token is a statement's start when what comes before it on the line ends a statement, a label or a condition
# Port 1049 (cars2-nx F6, 2026-12-26): the last colon of `std::` read as a label's, so a fence of a tree whose fences are still the
# generator's (tools/guest_fences.py not run) became `std::{ REX_CARD_FLUSH_G(); atomic_thread_fence(..); }`, 9,629 broken lines there. The
# token now begins at `std::`, so the flush stands in front of the whole fence (the peer's fix alone left such a fence without its flush).
STARTS = re.compile(r'(?:^\s*|[{};]\s*|\belse\s+|(?<!:):\s*|\)\s*(?:\[\[(?:un)?likely\]\]\s*)?)$')
PUSH = ['#pragma push_macro("REX_CARD")', '#pragma push_macro("REX_GUEST_CAS_C")', '#if REX_GEN_CARD_RUNS_ON',
        '#undef REX_CARD', '#define REX_CARD(ea) REX_CARD_RUN_G(ea)', '#undef REX_GUEST_CAS_C',
        '#define REX_GUEST_CAS_C(ea, p, e, d) REX_GUEST_CAS_RUN_G(ea, p, e, d)', '#endif']
POP = ['#pragma pop_macro("REX_GUEST_CAS_C")', '#pragma pop_macro("REX_CARD")']


def statement_end(line, start):
    """The index after the ';' (or the closing '}' of a braced statement) of the statement starting at `start`, or
    None when it does not end on this line at bracket depth 0."""
    depth = 0
    i = start
    while i < len(line):
        c = line[i]
        if line.startswith('//', i):
            return None
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
            if depth < 0:
                return None
            if depth == 0 and c == '}' and line[start:i + 1].lstrip().startswith(('do', '{')):
                # a braced statement (do { } while (0) ends at its ';' below; a bare block here)
                pass
        elif c == ';' and depth == 0:
            return i + 1
        elif c == '"':
            return None
        i += 1
    return None


def wrap_line(line, quiet=frozenset()):
    """The line with each statement that starts with a sync token wrapped, or None when one cannot be. A direct
    call of a function in `quiet` (its tree cannot synchronise: game-code idea 73) is left as it is."""
    out, pos = '', 0
    while True:
        m = SYNC.search(line, pos)
        if not m:
            return out + line[pos:]
        c = CALLEE.match(line, m.start())
        if c and (c.group(2) or c.group(3) or c.group(4)) in quiet:
            out += line[pos:c.end()]
            pos = c.end()
            continue
        im = IMPORT_NAME.match(line, m.start())
        if im and im.group(1) in no_flush_imports():  # (game-code idea 141: no flush point)
            out += line[pos:m.end()]
            pos = m.end()
            continue
        before = line[:m.start()]
        if '//' in before:  # inside a comment: nothing more on this line is code
            return out + line[pos:]
        if not STARTS.search(before):
            # e.g. `REX_PROMOTED_CALL(0x.., sub_X)` names a function without calling it: the call is the statement
            # that starts later on the line; anything else (a call inside an expression) is unknown here.
            if re.match(r'\bsub_[0-9A-F]{8}\(|return|' + NAMED, line[m.start():]):
                return None
            out += line[pos:m.end()]
            pos = m.end()
            continue
        end = statement_end(line, m.start())
        if end is None:
            return None
        out += line[pos:m.start()] + WRAP_OPEN + line[m.start():end] + ' }'
        pos = end


def has_loop(body):
    """A backward goto: a label the body defines before a goto to it."""
    seen = set()
    for l in body:
        m = re.match(r'^(loc_[0-9A-F]+):', l)
        if m:
            seen.add(m.group(1))
        for g in re.findall(r'goto (loc_[0-9A-F]+);', l):
            if g in seen:
                return True
    return False


def rewrite(lines, quiet=frozenset()):
    """(new lines, functions given runs, functions left as they were)."""
    out, runs, left = [], 0, 0
    i = 0
    while i < len(lines):
        m = FUNC.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        j = i + 1
        while j < len(lines) and lines[j] != '}':
            j += 1
        body = lines[i + 1:j]
        stores = sum(len(CARDED.findall(l)) for l in body if not l.lstrip().startswith('//'))
        new_body = None
        wanted = stores >= 2 or (LOOP_ONE and stores == 1 and has_loop(body))  # game-code idea 75
        if wanted and not any(SKIP.search(l) for l in body if not l.lstrip().startswith('//')):
            new_body = []
            for l in body:
                if l.lstrip().startswith('//') or not SYNC.search(l):
                    new_body.append(l)
                    continue
                w = wrap_line(l, quiet)
                if w is None:
                    new_body = None
                    break
                new_body.append(w)
            if new_body is not None:
                k = next((n for n, l in enumerate(new_body) if PROLOGUE.match(l)), None)
                if k is None:
                    new_body = None
                else:
                    new_body.insert(k + 1, '\tREX_CARD_RUN_DECL_G' + MARK)
        if new_body is None:
            left += wanted
            out.extend(lines[i:j + 1])
        else:
            runs += 1
            out.extend(p + MARK for p in PUSH)
            out.append(lines[i])
            out.extend(new_body)
            out.append('\t' + FLUSH.strip() + MARK)  # a function that ends without a return
            out.append(lines[j])
            out.extend(p + MARK for p in POP)
        i = j + 1
    return out, runs, left


def quiet_functions(files, copies):
    """Game-code idea 73: the generated functions whose tree cannot tell another thread about stores: no fence,
    atomic, indirect or promoted call, trap, import, memory-mapped access, setjmp or longjmp in their body, and every
    direct callee such a function too. A call without __imp__ goes through a hook: only a machine copy's (its body is
    the generated one's) is followed, any other hook may do anything. A function outside the tree counts as one that
    can synchronise."""
    bodies = {}
    for path in files:
        lines = open(path, encoding='utf-8').read().split('\n')
        i = 0
        while i < len(lines):
            m = FUNC.match(lines[i])
            if not m:
                i += 1
                continue
            j = i + 1
            while j < len(lines) and lines[j] != '}':
                j += 1
            if m.group(1):  # (a leaf copy, inl_sub_X, is its original's text: the original stands for it)
                bodies[m.group(1)] = [l for l in lines[i + 1:j] if not l.lstrip().startswith('//')]
            i = j + 1
    syncs, callers = set(), {}
    for name, body in bodies.items():
        for l in body:
            if SYNC_BODY.search(l) or syncing_imports(l):  # (idea 141)
                syncs.add(name)
            for c in CALLEE.finditer(l):
                callee = c.group(2) or c.group(3) or c.group(4)
                hooked = c.group(2) and not c.group(1) and callee not in copies
                if hooked or callee not in bodies:
                    syncs.add(name)
                else:
                    callers.setdefault(callee, set()).add(name)
    work = list(syncs)
    while work:
        f = work.pop()
        for caller in callers.get(f, ()):
            if caller not in syncs:
                syncs.add(caller)
                work.append(caller)
    return frozenset(n for n in bodies if n not in syncs)


def copy_names(gen):
    """The machine copies in place (their headers in <gen>/hot)."""
    # banjo-nx (2026-12-19): a named function's copy (n_rex_<name>.h) is that function's; n_<ADDRESS>.h sub_<ADDRESS>'s.
    out = set()
    for f in glob.glob(os.path.join(gen, 'hot', 'n_*.h')):
        stem = os.path.splitext(os.path.basename(f))[0][2:]
        out.add('sub_' + stem if re.fullmatch(r'[0-9A-F]{8}', stem) else stem)
    return out


def restore(lines):
    out = []
    for l in lines:
        if l.endswith(MARK):
            continue
        if WRAP_OPEN in l:
            # `{ REX_CARD_FLUSH_G(); <statement> }` -> `<statement>` (innermost first: wraps never nest)
            while WRAP_OPEN in l:
                s = l.index(WRAP_OPEN)
                end = statement_end(l, s + len(WRAP_OPEN))
                assert end is not None and l[end:end + 2] == ' }', l
                l = l[:s] + l[s + len(WRAP_OPEN):end] + l[end + 2:]
        out.append(l)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp')))
    if not files:
        sys.exit('ERROR (post-codegen patch): gen_card_runs: no generated files in %s' % a.gen)
    runs = left = changed = 0
    quiet = frozenset()
    if ON and CALL_SYNCS and not a.restore:
        quiet = quiet_functions(files, copy_names(a.gen))  # (a wrapped call still names its callee)
    for path in files:
        text = open(path, encoding='utf-8').read()
        lines = restore(text.split('\n'))
        if ON and not a.restore:
            lines, r, lf = rewrite(lines, quiet)
            runs += r
            left += lf
        new = '\n'.join(lines)
        if new != text:
            changed += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='\n').write(new)
    if quiet:
        print('gen_card_runs: %d generated functions whose tree cannot synchronise: no flush before a call of them '
              '(game-code idea 73)' % len(quiet))
    if a.restore:
        print('gen_card_runs: store-card runs taken out (%d files)' % changed)
    else:
        print('gen_card_runs%s: store-card runs in %d generated functions, %d left as they were (a statement not '
              'wrapped with certainty); %d files changed (game-code idea 16%s)' %
              (' (check only)' if a.check else '', runs, left, changed, '' if ON else ': OFF'))


if __name__ == '__main__':
    main()
