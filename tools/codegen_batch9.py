#!/usr/bin/env python3
"""Port 1291: game-code batch 9's universal codegen edits (docs/game-code-ideas.md) as one post-codegen step. It runs behind
tools/codegen_batch8.py and in front of tools/card_order.py: those last steps mark what the text needs, so they must see the final one.

  python tools/codegen_batch9.py --gen <app/generated folder> [--list] [--only a,b] [--skip a,b] [--jobs N]

What it is. Batch 9 looked for what GCC (AArch64, -O3) cannot find in the recompiled C++ of the hot copies (app/generated/hot): registers
handed over in memory that nobody reads, calls that need no frame, two tests that are one, a byte swap that is not needed. Each edit is a
rule about the shape of the code, from data flow over the whole function, never about a game: a name and a number (i500 ...), its
docstring says what it does and why it is exact. A predictor (every hot unit compiled with the edits, weighed by the console's profile)
kept those that make the main or the draw thread faster together with the others. The rules are in tools/batch9/, one file per group.

Where an edit cannot show that it is exact at a place, it leaves the place as it is.

How it runs. The rules go one after the other in the tested order. Within a rule the hot copies are independent of each other, so they are
shared among processes (--jobs, default the machine's processors, at most 12); what a rule changes in a shared file (renut_pch.h) is
brought together after the rule and must be the same from every process. The result does not depend on --jobs
(tools/tests/codegen_batch9_test.py). Nothing is written to disk until every rule has run, and then only the files whose text changed.

Switches (as RENUT_CODEGEN_BATCH8 has them):

  RENUT_CODEGEN_BATCH9=0                  the whole step off (nothing is changed)
  RENUT_CODEGEN_BATCH9=i530b,i560,...     only these edits
  RENUT_CODEGEN_BATCH9_OFF=i809,i500d     these edits off, the others on
  RENUT_CODEGEN_BATCH9_JOBS=1             one process

An edit that fails (an exception) is taken back as a whole, named, and the others go on; RENUT_POST_CODEGEN_STRICT=1 makes that an error.

The reset guard's loops. tools/reset_guard.py, a later step, skips all rounds but the last of a loop that it knows by its text (console,
27 December 2026: the main thread -1.94 %), more than any edit here saves. So behind every edit each changed copy with such a loop is put
to that tool: where it would now take fewer loops than before the edit, the copy is given back as it was, and the edit's line in the log
names it. If the edit has also changed lines of a shared file that stood there before (not only added some), the copies it changed count
on them, and the edit is taken back as a whole. The last line but one says how many loops there were and are. RENUT_RESET_GUARD=0: none
of this.
What a line writes. Every rule asks tools/line_reader.py which registers a line reads and writes; a macro that is handed registers stands in
its tables. A rule that brings a macro or function nobody knows there into a copy, or a macro whose own text writes an argument that the
table calls read only, is taken back and named: the rules behind it would carry a value over a register that has just changed.
Functions with a name. A port may name guest functions (its functions toml: rex_qsort in place of sub_82C08D40). The rules know a function
by sub_<address>, and their proofs over the whole program ("no function reads v9 on entry", "nobody reads r5 behind this return") count
what they find; their patterns know a call by it. So they read the plain files and the hot copies with every name replaced by the address
that <project>_init.cpp gives, and what is written has the names again (tools/named_functions.py).
Run on its own output the step changes nothing: the first line of the pch's addition is its mark. It does not take its work back out
(post_codegen.py runs on a tree the generator has just written).
"""
import argparse
import builtins
import fnmatch
import glob as real_glob
import importlib.util
import io
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import line_reader  # noqa: E402
from named_functions import Copies, by_address, function_names  # noqa: E402
MARK = '// port 1291: tools/codegen_batch9.py has run'

# The tested order: rule, the file of tools/batch9 it is in, and `all` where it reads every copy, not only the one it works on.
RULES = os.environ.get('RENUT_CODEGEN_BATCH9_RULES') or os.path.join(HERE, 'batch9')  # (another folder: the test's)
ORDER = [l.split() for l in open(os.path.join(RULES, 'order.txt'), encoding='utf-8') if l.strip() and not l.startswith('#')] \
    if os.path.isfile(os.path.join(RULES, 'order.txt')) else []


# ---------------------------------------------------------------------------------------------------------------------------
# Functions with a name (see the docstring)
# ---------------------------------------------------------------------------------------------------------------------------
PLAIN = re.compile(r'/generated/\w+_recomp\.\d+\.cpp$')
COPY = re.compile(r'/generated/hot/\w+\.h$')


# ---------------------------------------------------------------------------------------------------------------------------
# The tree in memory: every file a rule opens is read once; what it writes stays here until the end
# ---------------------------------------------------------------------------------------------------------------------------
class Tree:
    def __init__(self, root, mine=None):
        self.root = root.replace('\\', '/')
        self.now = {}      # path -> bytes
        self.changed = {}  # path -> bytes before this rule's first write
        self.mine = mine   # the hot copies this process works on (None: all)
        self.left = []     # the copies the last rule had to give back (Guard)
        self.names = None  # {name: address} of the guest functions with a name, once a plain file is read
        self.copies = None  # the same for the hot copies: `now` holds them by address, by_name() gives a file's own text
        self.plain = {}    # path -> a plain file's bytes with the names replaced (instead of `now`: these files are 250 MB)

    def key(self, p):
        return os.path.normpath(str(p)).replace('\\', '/')

    def read(self, p):
        k = self.key(p)
        if k not in self.now:
            with builtins.open(k, 'rb') as f:
                data = f.read()
            self.now[k] = self.names_of_copies().by_address(data) if COPY.search(k) else data
        return self.now[k]

    def names_of_copies(self):
        if self.copies is None:
            self.copies = Copies(self.root + '/app/generated')
        return self.copies

    def by_name(self, files):
        """{path: bytes} as the files are to be written, those left out whose text is the disk's"""
        out = {k: self.names_of_copies().by_name(v) for k, v in files.items()}
        return {k: v for k, v in out.items() if v != disk(k)}

    def read_plain(self, p):
        k = self.key(p)
        if self.names is None:
            self.names = function_names(self.root + '/app/generated')
        if not self.names or k in self.changed:
            return self.read(k)
        if k not in self.plain:
            old = self.read(k)
            new = by_address(old.decode('utf-8', 'surrogateescape'), self.names).encode('utf-8', 'surrogateescape')
            if new == old:
                return old
            self.plain[k] = new
            self.now.pop(k)  # (nothing writes these files; whoever wants the bytes themselves reads them again)
        return self.plain[k]

    def write(self, p, data):
        k = self.key(p)
        if k not in self.changed:
            self.changed[k] = self.read(k) if (k in self.now or os.path.isfile(k)) else None
        self.now[k] = data

    def open(self, p, mode='r', encoding=None, errors=None, newline=None, **_):
        if 'w' in mode:
            return Out(self, p, 'b' in mode, encoding or 'utf-8', newline)
        if 'b' in mode:
            return io.BytesIO(self.read(p))
        t = self.read_plain(p) if PLAIN.search(self.key(p)) else self.read(p)
        t = t.decode(encoding or 'utf-8', errors or 'strict')
        if newline is None:
            t = t.replace('\r\n', '\n').replace('\r', '\n')
        return io.StringIO(t, newline='')

    def hot(self, root=None):
        if self.mine is not None:
            return list(self.mine)
        return self.every()

    def every(self, root=None):
        return sorted(p.replace('\\', '/') for p in real_glob.glob(self.root + '/app/generated/hot/n_*.h'))


class Out:
    def __init__(self, tree, p, binary, encoding, newline):
        self.t, self.p, self.b, self.e, self.n, self.parts = tree, p, binary, encoding, newline, []

    def write(self, s):
        self.parts.append(s)
        if not self.b:  # `open(p, 'w').write(t)` without a close: every write is the file's text so far
            self._put()
        return len(s)

    def _put(self):
        if self.b:
            self.t.write(self.p, b''.join(self.parts))
        else:
            s = ''.join(self.parts)
            if self.n is None and os.linesep != '\n':
                s = s.replace('\n', os.linesep)
            self.t.write(self.p, s.encode(self.e))

    def close(self):
        self._put()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def __del__(self):
        if self.b and self.parts:
            self._put()
            self.parts = []


class Glob:
    """glob for the rules: this process's hot copies only."""

    def __init__(self, tree):
        self.t = tree

    def glob(self, pattern, recursive=False):
        g = pattern.replace('\\', '/')
        if '/app/generated/hot/' in g and self.t.mine is not None:
            want = g.rsplit('/', 1)[1]
            return [p for p in self.t.mine if fnmatch.fnmatch(p.rsplit('/', 1)[1], want)]
        return [p.replace('\\', '/') for p in real_glob.glob(pattern, recursive=recursive)]


def load_module(name, tree):
    path = os.path.join(RULES, name + '.py')
    spec = importlib.util.spec_from_file_location('batch9_' + name, path)
    m = importlib.util.module_from_spec(spec)
    m.HOT, m.EVERY, m.IDEAS = tree.hot, tree.every, {}  # (some rules register themselves)
    m.IMAGE_PATH = os.environ.get('RENUT_CODEGEN_BATCH9_IMAGE') or None
    spec.loader.exec_module(m)
    m.HOT = tree.hot  # a module's own definition gives way
    m.open = tree.open
    m.glob = Glob(tree)
    return m


# ---------------------------------------------------------------------------------------------------------------------------
# The reset guard's loops (see the docstring)
# ---------------------------------------------------------------------------------------------------------------------------
class Guard:
    """What tools/reset_guard.py would do with a copy's text; `on` is False without the tool or with its switch off."""

    def __init__(self):
        self.on, self.seen = False, {}
        if os.environ.get('RENUT_RESET_GUARD', '1') == '0' or not os.path.isfile(os.path.join(HERE, 'reset_guard.py')):
            return
        spec = importlib.util.spec_from_file_location('batch9_reset_guard', os.path.join(HERE, 'reset_guard.py'))
        self.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.tool)
        self.tool.print = lambda *a, **k: None  # (why it leaves a loop alone: it says so itself when it runs)
        self.head, self.on = self.tool.HEAD.encode(), True

    def loops(self, key, data):
        """The loops it takes in this text, -1 where it could not read the text to its end."""
        if not self.on or data is None or self.head not in data:
            return 0
        if self.seen.get(key, (None,))[0] != data:
            took = []
            try:
                self.tool.apply(data.decode('utf-8'), key, took)
                self.seen[key] = (data, len(took))
            except Exception:  # noqa: BLE001 (whatever it is, the step itself would stop there)
                self.seen[key] = (data, -1)
        return self.seen[key][1]

    def give_back(self, tree):
        """Gives the copies back in which the rule that has just run left fewer loops. Their names; and is the rest of its work whole?"""
        left = []
        for k, b in tree.changed.items():
            if '/generated/hot/' in k and b is not None and tree.now[k] != b and self.on and (self.head in b or self.head in tree.now[k]):
                if self.loops(k, b) > self.loops(k, tree.now[k]):
                    tree.now[k] = b
                    left.append(os.path.basename(k))
        whole = all(b is None or only_added(b, tree.now[k]) for k, b in tree.changed.items() if '/generated/hot/' not in k)
        return sorted(left), whole


_CALLED = re.compile(rb'\w+(?=[(<])')


def unread(tree):
    """What the rule that has just run wrote and tools/line_reader.py does not know: the next rules would not see which registers such a line writes. Either a
    macro or function that is new in a copy, is handed a register and stands in no table there, or a new macro of a shared file that writes an argument though
    the table says that it only reads it."""
    seen = tree.__dict__.setdefault('called', {})  # {copy: (its text, the names called in it)}
    for k, b in tree.changed.items():
        new = tree.now[k]
        if new == b:
            continue
        if '/generated/hot/' in k:
            old = seen[k][1] if k in seen and seen[k][0] == b else set(_CALLED.findall(b or b''))
            names = set(_CALLED.findall(new))
            seen[k] = (new, names)
            odd = {n.decode() for n in names - old if line_reader._kind(n.decode()) == '?'}
            for l in new.decode('utf-8', 'replace').split('\n') if odd else ():
                if any(n in l for n in odd):
                    for n in sorted(line_reader.unnamed(l) & odd):
                        return UNREAD % (n, os.path.basename(k), l.strip()[:120])
        elif k.endswith(('.h', '.cpp')):
            had = set((b or b'').split(b'\n'))
            for n, a in line_reader.false_names(b'\n'.join(l for l in new.split(b'\n') if l not in had).decode('utf-8', 'replace')).items():
                return UNREAD % (n, os.path.basename(k), 'it writes argument %s' % ', '.join(map(str, a)))
    return ''


UNREAD = 'what %s does with its registers does not stand in tools/line_reader.py (%s: %s)'
TANGLED = "the reset guard's loops in %s, and it changes lines of a shared file"


def only_added(old, new):
    """Do all lines of old stand in new, in their order? (Empty lines do not count.)"""
    it = (l.rstrip() for l in new.split(b'\n'))
    return old == new or all(l.rstrip() in it for l in old.split(b'\n') if l.strip())


# ---------------------------------------------------------------------------------------------------------------------------
# One process
# ---------------------------------------------------------------------------------------------------------------------------

def _run_rule(tree, mods, rule, module, guard=None):
    """Runs one rule on this process's copies. (text it printed, the shared files it changed, error, how many copies it changed).
    tree.left: the copies given back for the reset guard's loops"""
    tree.changed, tree.left = {}, []
    if module not in mods:
        try:
            mods[module] = load_module(module, tree)
        except Exception as e:  # noqa: BLE001
            return '', {}, 'batch9/%s.py does not load: %s: %s' % (module, type(e).__name__, e), 0
    m = mods[module]
    fn = [f for n, f in vars(m).items() if callable(f) and re.match(r'%s(?:_|$)' % re.escape(rule), n)]
    if len(fn) != 1:
        return '', {}, 'no single function for %s in batch9/%s.py' % (rule, module), 0
    tree.changed = {}
    out = io.StringIO()
    m.print = lambda *a, sep=' ', end='\n', file=None, flush=False: out.write(sep.join(str(x) for x in a) + end)
    try:
        fn[0](tree.root)
    except Exception as e:  # noqa: BLE001 (taken back and named; see the docstring)
        import traceback
        _undo(tree)
        at = traceback.extract_tb(e.__traceback__)[-1]
        return out.getvalue(), {}, '%s: %s (%s:%d)' % (type(e).__name__, e, os.path.basename(at.filename), at.lineno), 0
    error = unread(tree)
    if error:
        _undo(tree)
        return out.getvalue(), {}, error, 0
    left, whole = guard.give_back(tree) if guard else ([], True)
    if left and not whole:
        _undo(tree)
        return out.getvalue(), {}, TANGLED % ', '.join(left), 0
    tree.left = left
    shared = {k: tree.now[k] for k, b in tree.changed.items() if '/generated/hot/' not in k and tree.now[k] != b}
    return out.getvalue(), shared, '', sum('/generated/hot/' in k and tree.now[k] != b for k, b in tree.changed.items())


def _loops(tree, guard):
    """How many loops the reset guard's step takes in this process's copies as they are now"""
    return sum(max(0, guard.loops(tree.key(p), tree.read(p))) for p in tree.hot()) if guard.on else 0


def _undo(tree):
    for k, b in tree.changed.items():
        if b is None:
            tree.now.pop(k, None)
        else:
            tree.now[k] = b


def _worker(conn, root, mine):
    sys.setrecursionlimit(10000)
    tree, mods, guard = Tree(root, mine), {}, Guard()
    while True:
        msg = conn.recv()
        if msg[0] == 'rule':
            conn.send(_run_rule(tree, mods, msg[1], msg[2], guard) + (tree.left,))
        elif msg[0] == 'loops':
            conn.send(_loops(tree, guard))
        elif msg[0] == 'undo':
            _undo(tree)
            conn.send(True)
        elif msg[0] == 'shared':
            tree.now.update(msg[1])
            conn.send(True)
        elif msg[0] in ('mine', 'end'):  # this process's copies as they are now, where they changed
            own = mine_set(mine)
            conn.send({k: v for k, v in tree.now.items() if k in own and tree.names_of_copies().by_name(v) != disk(k)})
            if msg[0] == 'end':
                return


def mine_set(mine):
    return {os.path.normpath(p).replace('\\', '/') for p in mine}


def disk(p):
    if not os.path.isfile(p):  # a file that a rule makes
        return b''
    with builtins.open(p, 'rb') as f:
        return f.read()


# ---------------------------------------------------------------------------------------------------------------------------
# All of them
# ---------------------------------------------------------------------------------------------------------------------------
def numbers(text):
    """The counts of two processes' reports added up: the first line's `N places` (the rest is left out)."""
    m = re.search(r'(\d+) (?:places|sites)', text)
    return int(m.group(1)) if m else 0


def given_back(names):
    return "  AS BEFORE, for the reset guard's loops: " + ', '.join(sorted(names)) if names else ''


def run_all(root, rules, jobs, say=print):
    """Runs the rules on root (the folder that holds app/). The changed files' new text, {path: bytes}, and the names of failed rules."""
    root = os.path.abspath(root).replace('\\', '/')
    files = Tree(root).hot()
    jobs = max(1, min(jobs, len(files) or 1))
    # the largest first, each to the process with the least so far
    shares = [[0, []] for _ in range(jobs)]
    for size, p in sorted(((os.path.getsize(p), p) for p in files), reverse=True):
        s = min(shares, key=lambda x: x[0])
        s[0] += size
        s[1].append(p)
    shares = [sorted(s[1]) for s in shares]
    failed, shared_now = [], {}
    if jobs == 1:
        sys.setrecursionlimit(10000)
        tree, mods, guard = Tree(root, shares[0]), {}, Guard()
        before = _loops(tree, guard)
        for rule, module, _ in rules:
            t0 = time.time()
            text, shared, error, files_ = _run_rule(tree, mods, rule, module, guard)
            shared_now.update(shared)
            if error:
                failed.append(rule)
            say('  %-7s %6d places in %4d copies%s  %5.1f s%s%s' % (rule, numbers(text), files_, ' + pch' if shared else '      ', time.time() - t0,
                                                                    '  TAKEN BACK: ' + error if error else '', given_back(tree.left)))
        if guard.on:
            say("codegen_batch9: the reset guard's loops: %d before, %d now" % (before, _loops(tree, guard)))
        changed = {k: v for k, v in tree.now.items() if '/generated/hot/' in k}
    else:
        import multiprocessing as mp
        ctx = mp.get_context('spawn')
        W = []
        for mine in shares:
            a, b = ctx.Pipe()
            p = ctx.Process(target=_worker, args=(b, root, mine), daemon=True)
            p.start()
            W.append((a, p))
        def loops():
            for c, _ in W:
                c.send(('loops',))
            return sum([c.recv() for c, _ in W])
        before = loops()
        for n, (rule, module, every) in enumerate(rules):
            t0 = time.time()
            if every and n:  # the others' copies as they are now
                for c, _ in W:
                    c.send(('mine',))
                now = {}
                for c, _ in W:
                    now.update(c.recv())
                for c, _ in W:
                    c.send(('shared', now))
                for c, _ in W:
                    c.recv()
            for c, _ in W:
                c.send(('rule', rule, module))
            R = [c.recv() for c, _ in W]
            errors = [r[2] for r in R if r[2]]
            shared, clash = {}, ''
            for r in R:
                for k, v in r[1].items():
                    if k in shared and shared[k] != v:
                        clash = 'the processes made different texts of ' + os.path.basename(k)
                    shared[k] = v
            left = [q for r in R for q in r[4]]
            if left and not errors and not clash and not all(only_added(shared_now.get(k) or disk(k), v) for k, v in shared.items()):
                clash = TANGLED % ', '.join(sorted(left))  # (another process changed the lines)
            if errors or clash:
                for c, _ in W:
                    c.send(('undo',))
                for c, _ in W:
                    c.recv()
                # the shared files as they were in every process: a process that failed has taken its own back already
                back = {k: shared_now.get(k) or disk(k) for k in shared}
                shared = back
                failed.append(rule)
            if shared:
                for c, _ in W:
                    c.send(('shared', shared))
                for c, _ in W:
                    c.recv()
                shared_now.update(shared)
            say('  %-7s %6d places in %4d copies%s  %5.1f s%s%s' % (
                rule, sum(numbers(r[0]) for r in R), sum(r[3] for r in R), ' + pch' if shared else '      ', time.time() - t0,
                '  TAKEN BACK: ' + (errors + [clash])[0] if errors or clash else '', given_back([] if errors or clash else left)))
        if Guard().on:
            say("codegen_batch9: the reset guard's loops: %d before, %d now" % (before, loops()))
        changed = {}
        for c, _ in W:
            c.send(('end',))
        for c, p in W:
            changed.update(c.recv())
            p.join()
    changed.update(shared_now)
    return Tree(root).by_name(changed), failed


def chosen(only=None, skip=None):
    env, off = os.environ.get('RENUT_CODEGEN_BATCH9', ''), os.environ.get('RENUT_CODEGEN_BATCH9_OFF', '')
    want = set(x.strip().split('_')[0] for x in (only or (env if env not in ('', '1') else '')).split(',') if x.strip())
    out = set(x.strip().split('_')[0] for x in ((skip or '') + ',' + off).split(',') if x.strip())
    names = {r[0] for r in ORDER}
    for x in sorted((want | out) - names - {'0'}):
        print('codegen_batch9: no edit is called %s' % x)
    return [(r[0], r[1], 'all' in r[2:]) for r in ORDER if (not want or r[0] in want) and r[0] not in out]


def free_memory():
    """bytes of memory nobody uses now; None where the system does not say"""
    try:
        if os.name == 'nt':
            import ctypes
            class Status(ctypes.Structure):
                _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong)] + [(n, ctypes.c_ulonglong) for n in 'total free page_total page_free v_total v_free ext'.split()]
            s = Status(); s.length = ctypes.sizeof(s)
            return s.free if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)) else None
        with open('/proc/meminfo') as f:
            return next((int(l.split()[1]) * 1024 for l in f if l.startswith('MemAvailable:')), None)
    except Exception:
        return None


def jobs_by_memory(most, free):
    """Port 2097 (2026-12-29): a process of a large game takes up to 1.1 GB. Two games' twelve filled 31 GB, and the page file the disk. 2 GB stay for the others."""
    return most if free is None else max(1, min(most, int((free / 2**30 - 2) / 1.1)))


def main():
    ap = argparse.ArgumentParser(description='Port 1291: batch 9 of the universal codegen edits')
    ap.add_argument('--gen', help='the app/generated folder')
    ap.add_argument('--image', help='the unpacked game image, for the rules that read the read-only data (they get it as IMAGE_PATH)')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--only')
    ap.add_argument('--skip')
    ap.add_argument('--jobs', type=int, default=int(os.environ.get('RENUT_CODEGEN_BATCH9_JOBS', '0')))
    a = ap.parse_args()
    if a.list or not a.gen:
        for r in ORDER:
            print('%-7s batch9/%s.py' % (r[0], r[1]))
        return 0
    if os.environ.get('RENUT_CODEGEN_BATCH9', '1') == '0' and not a.only:
        print('codegen_batch9: off (RENUT_CODEGEN_BATCH9=0)')
        return 0
    gen = os.path.abspath(a.gen)
    if os.path.basename(gen) != 'generated' or os.path.basename(os.path.dirname(gen)) != 'app':
        print('codegen_batch9: --gen must be a folder .../app/generated; nothing changed')
        return 0
    pch = os.path.join(gen, 'renut_pch.h')
    if not os.path.isfile(pch) or not os.path.isdir(os.path.join(gen, 'hot')):
        print('codegen_batch9: no renut_pch.h or no hot copies in %s; nothing changed' % gen)
        return 0
    if MARK.encode() in disk(pch):
        print('codegen_batch9: has run on this tree already; nothing changed')
        return 0
    os.environ['RENUT_CODEGEN_BATCH9_IMAGE'] = os.path.abspath(a.image) if a.image and os.path.isfile(a.image) else ''  # (the other processes too)
    t0 = time.time()
    rules = chosen(a.only, a.skip)
    jobs = a.jobs or jobs_by_memory(min(12, os.cpu_count() or 1), free_memory())
    changed, failed = run_all(os.path.dirname(os.path.dirname(gen)), rules, jobs)
    k = os.path.normpath(pch).replace('\\', '/')
    text = changed.get(k) or disk(pch)
    nl = b'\r\n' if b'\r\n' in text[:4000] else b'\n'
    changed[k] = text + (b'' if text.endswith(b'\n') else nl) + MARK.encode() + nl
    src = [p for p in changed if '/generated/' not in p]
    if src:  # the rules of this step write generated files only
        print('codegen_batch9: a rule wanted to change %s: left as they are' % ', '.join(os.path.basename(p) for p in src))
    n = 0
    for p, b in sorted(changed.items()):
        if '/generated/' in p:
            with builtins.open(p, 'wb') as f:
                f.write(b)
            n += 1
    print('codegen_batch9: %d edits, %d files changed, %d processes, %.0f s%s' % (
        len(rules) - len(failed), n, jobs, time.time() - t0, '; TAKEN BACK: ' + ', '.join(failed) if failed else ''))
    if failed and os.environ.get('RENUT_POST_CODEGEN_STRICT') == '1':
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
