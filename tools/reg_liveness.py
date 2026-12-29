#!/usr/bin/env python3
"""sasrt-nx (2026-11-12, docs/calling-convention-plan.md, stage 1): whole-program register liveness of the guest code,
vector registers included, for the localized copies' call sites.

tools/leaf_dead_stores.py's analysis (UE to a fixed point over the call graph, per call site the registers live after
it, LiveOut to a fixed point, everything live for functions with an address outside direct calls) with three changes:
  - the masks hold the vector registers too (bits: r0-r31 0-31, f0-f31 32-63, v0-v127 64-191), with what each VMX /
    VMX128 instruction reads and writes (forms that also read their destination, or that this table does not know,
    read it: vmaddfp128 / vmaddcfp128 / vnmsubfp128 use vD as an input, vsel128 uses it as the mask, vrlimi128 and
    vpkd3d128 insert into it; the left / right / element loads keep the rest of the register);
  - an indirect call reads everything but the scratch vector registers v0, v32-v63 (THE assumption: a function
    reached through a pointer follows the calling convention, under which those are undefined on entry; the 360
    compiler cannot know the callers of such a function, LTCG included). General and float registers: everything, as
    in leaf_dead_stores.py;
  - the save / restore helpers read (save) or write (restore) the registers their name says, and r0, r11, r12.
Output (out/reg_liveness.json, with the tree it belongs to): per function its LiveOut (all banks) and per direct call
site (by the index of its guest instruction in the function) the registers that need not be handed to the callee:
neither read by the callee before it writes them (UE) nor live after the call (read later in the caller before being
written, or live after the caller returns). tools/localize_native.py leaves those stores out of a real call's hand-over
and leaves vector write-backs no caller reads out of a return (both exact: what nobody reads).

  python tools/reg_liveness.py --gen app/generated [--image out/renut_image.bin] [--check]

renut-ultimate (2026-11-12, port 121, sasrt-nx's batch_cc2: docs/ultimate-fixes.md row 121): main() follows the base's
leaf_dead_stores.py (the named guest functions analysed through tools/dead_ctx_defs.py, the border stubs resolved, the
hand natives of app/src/cpu/hot/hand.txt), and the base parser's mid-asm hook blocks (hook_block) take this file's
masks.
"""
import argparse
import collections
import functools
import glob
import hashlib
import inspect
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import leaf_dead_stores as lds  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_JSON = os.path.join(ROOT, 'out', 'reg_liveness.json')
# renut-ultimate (2026-12-09, game-code idea 89; docs/game-code-ideas.md): the CR fields and CTR too, bits 192-199
# (cr0-cr7) and 200 (ctr): what a compare, a record form, a conditional branch, mtctr / bdnz / bctr read and write
# (cr_ctr_defuse below). XER is not in the masks (its summary-overflow bit, which every compare copies, needs its
# own argument). RENUT_LIVENESS_CR_CTR=0: the masks as before (192 bits; every function's CR fields and CTR are
# then unknown to tools/localize_native.py, which keeps them as it did).
CR_CTR = os.environ.get('RENUT_LIVENESS_CR_CTR', '1') != '0'
# renut-ultimate (2026-12-10, game-code idea 124; docs/game-code-ideas.md): XER as bit 201, by its carry bit (CA): what
# reads CA (addze, subfe, adde, addme, subfze, subfme, mcrxr, mfxer) and what sets it (the carrying adds and subtracts,
# the algebraic shifts, mtxer). Its summary-overflow bit (SO), which every compare and record form copies into its CR
# field, is no read here: no instruction of the tree sets it (no overflow-recording form; the one mtxer, the context
# restore, returns before any compare or call), so it is 0 in every value XER ever holds and a stale copy reads the
# same; checked over the whole tree in main() (xer_so_constant), else the file says 'xer': false and
# tools/localize_native.py keeps XER as before. Its OV bit only mfxer reads (none in the tree). The convention makes
# XER volatile, as CTR: dead after a return to a caller that follows it, unread on entry by a pointer's target (checked
# with idea 91's). The generator's own form keeps a function's XER in a fresh local in most functions already; in the
# copies of the others XER was handed over at every call and written back at every return.
# RENUT_LIVENESS_XER=0: as before (201 bits).
XER_LIVE = CR_CTR and os.environ.get('RENUT_LIVENESS_XER', '1') != '0'
NBITS = 202 if XER_LIVE else 201 if CR_CTR else 192
ALL = (1 << NBITS) - 1


def R(n):
    return 1 << n


def F(n):
    return 1 << (32 + n)


def V(n):
    return 1 << (64 + n)


def CR(n):
    return (1 << (192 + n)) if CR_CTR else 0


CTR = (1 << 200) if CR_CTR else 0
XER = (1 << 201) if XER_LIVE else 0  # game-code idea 124
CR_ALL = sum(CR(n) for n in range(8))
# The convention's volatile ones (idea 68's list): dead after a return to a caller that follows it.
CR_CTR_VOLATILE = CR(0) | CR(1) | CR(5) | CR(6) | CR(7) | CTR | XER
# game-code idea 126: every volatile register, for the checked indirect-call assumption (main())
INDIRECT_VOLATILE = (R(0) | sum(R(n) for n in range(3, 13)) | sum(F(n) for n in range(0, 14)) |
                     sum(V(n) for n in range(0, 14)) | sum(V(n) for n in range(32, 64)))
# (game-code idea 124) the forms that set and read the carry bit
CA_WRITE = frozenset('addc addic subfc subfic adde addze addme subfe subfze subfme sraw srawi srad sradi mtxer'.split())
CA_READ = frozenset('adde addze addme subfe subfze subfme mcrxr mfxer'.split())
SO_SETTERS = re.compile(r'^(?:add|addc|adde|addme|addze|subf|subfc|subfe|subfme|subfze|neg|mullw|mulld|divw|divwu|divd|'
                        r'divdu)o\.?$')
NO_ENTRY_POINTER = os.environ.get('RENUT_LIVENESS_NO_ENTRY_POINTER', '1') != '0'  # game-code idea 102


VMASK = sum(V(n) for n in range(128))
# The vector registers no function reached through a pointer reads on entry: v0 and v32-v63. NOT v1: in this game's
# code v1 is the first vector argument and the vector result (2026-11-12 census, scratchpad vec_abi_census.py: of
# the 45,146 pointer-reached functions, 100 read v1 on entry, 40 v2, 8 v3, none v0 or v32-v63; v1 is also the vector
# most read right after a call). Stage 1 had v1 here until 2026-11-12 16:30 (abCC1's build).
SCRATCH_V = V(0) | sum(V(n) for n in range(32, 64))
# sasrt-nx (2026-11-12): what a trap instruction reads besides its operands. ppc_trap (the generated pch) only logs and
# continues; the service traps (types 20, 26) read r3 / r4 for their debug string. Was ALL (leaf_dead_stores.py's
# rule), which made every function with a divide-by-zero check read every register. SASRT_REG_LIVENESS_TRAP_ALL=1: ALL.
TRAP_USE = (R(3) | R(4)) if os.environ.get('SASRT_REG_LIVENESS_TRAP_ALL', '0') != '1' else ALL


# banjo-nx (2026-11-19, the rebase on the ultimate base; a handoff): a game whose tools/cc_entry_census.py finds a
# pointer-reached function reading a scratch vector register on entry lists that register in
# app/config/scratch_vectors_read_on_entry.txt (a register per line, `#` comments with the function and why): it then
# stays live at every indirect call (an indirect call may reach that function), so the machine copies hand it over as
# the generated code does. Exact; a store more at each such site. N&B: v0, sub_82402910 (a message handler that stores
# v0 at +2784 on a path that does not load it first). A missing file: the convention as before.
def _entry_read_scratch():
    path = os.path.join(ROOT, 'app', 'config', 'scratch_vectors_read_on_entry.txt')
    m = 0
    if os.path.exists(path):
        for line in open(path, encoding='utf-8'):
            word = line.split('#')[0].strip()
            if re.fullmatch(r'v\d+', word) and int(word[1:]) < 128:
                m |= V(int(word[1:]))
    return m & SCRATCH_V


ENTRY_READ_V = _entry_read_scratch()
INDIRECT_SCRATCH_V = SCRATCH_V & ~ENTRY_READ_V  # scratch vectors an indirect call's target never reads on entry
INDIRECT_USE = ALL & ~INDIRECT_SCRATCH_V
# sasrt-nx (2026-11-12, stage 1b): calls through an app or SDK hook (a C++ replacement of the guest function) and calls
# of kernel imports / named functions follow the same convention: they read their arguments, never the scratch vector
# registers. SASRT_REG_LIVENESS_HOOKS_ABI=0: everything live at them, as leaf_dead_stores.py.
# nfsmw-nx (2026-12-01): both conventions OFF by default for Need for Speed: Most Wanted (the environment can still say
# 1). Its LTCG build breaks the exit convention: tools/cc_exit_census.py lists 18 indirect call sites with an EXIT_DEAD
# register read after them; at 8236B8D8 r11 is loaded before `bctrl` and a `bl 0x826BD9F0` and read after both
# (`rlwinm r4,r11,1,0,30`), a value-dependent read, and at 82451558 thirteen sites read scratch vector and float
# registers after their calls (a vector hit, so the hooks' side too). Only 825A4D90's `twi 31,r0,22` (a trap that is
# always taken) is value-independent. docs/nfsmw-ultimate-notes.md, "Calling convention".
HOOKS_ABI = os.environ.get('SASRT_REG_LIVENESS_HOOKS_ABI', '0') != '0'
HOOK_USE = INDIRECT_USE if HOOKS_ABI else ALL
# renut-ultimate (2026-12-10, game-code idea 105; docs/game-code-ideas.md): a kernel / XAM / CRT import's call reads
# what its host code reads (tools/import_reads.py: the parameters its definition marshals, a raw hook's ctx registers,
# nothing for a stub), not every argument register: KeTlsGetValue r3, the spin locks r3 (r4) and r13. The call counted
# as reading r3-r10 and f1-f13, which made those registers live before every call whose callee's tree reached an import
# (8,400 of the 20,346 functions entered through a pointer read r7 / r8 on entry that way, so every indirect call did),
# and kept them handed over and written back in the copies. The non-volatile registers (and r1, r2, r13) stay read, as
# a guest callback the host code might run would save them; the variadic ones (sprintf, DbgPrint: unknown), those an
# import's code hands its context on to unseen, and those whose name says they capture, unwind or raise keep HOOK_USE.
# RENUT_LIVENESS_IMPORT_ARGS=0: every import HOOK_USE, as before.
IMPORT_ARGS = os.environ.get('RENUT_LIVENESS_IMPORT_ARGS', '1') != '0'
IMPORT_VOLATILE = (R(0) | sum(R(n) for n in range(3, 13)) | sum(F(n) for n in range(0, 14)) | CR_CTR_VOLATILE |
                   sum(V(n) for n in range(0, 14)) | sum(V(n) for n in range(32, 64)))
CONTEXT_IMPORT = re.compile(r'Context|Capture|Unwind|jmp|Continue|Exception|RaiseStatus|Thread|Apc|Dpc')
# renut-ultimate (2026-12-10, game-code idea 131; docs/game-code-ideas.md): imports the pattern above takes by a word
# in their name but whose host code reads only its parameters and runs no guest code on the caller's context: an IRQL
# change (KeRaiseIrqlToDpcLevel matched "Dpc": 86 calls in Beautiful Katamari's spin-lock paths), the scheduling of
# other threads (ExCreateThread stays: its host code may seed the new context from the caller's), XMA contexts, a
# sleep. Each had read every register, so every function whose tree reached one did on entry, and its callers handed
# everything over. RtlCaptureContext, RtlUnwind, RtlRaiseException and the jmp / Continue ones stay.
# RENUT_LIVENESS_CONTEXT_NAMES=0: the pattern alone.
ARGS_ONLY_IMPORTS = frozenset('''KeRaiseIrqlToDpcLevel KfRaiseIrql KfLowerIrql KeSetBasePriorityThread
KeQueryBasePriorityThread KeSetAffinityThread KeSetCurrentProcessType ExTerminateThread NtSuspendThread
NtResumeThread KeResumeThread KeSuspendThread KiApcNormalRoutineNop KeEnableFpuExceptions KeDelayExecutionThread
XMACreateContext XMAReleaseContext XMAInitializeContext XMASetLoopData KeGetCurrentProcessType'''.split())
CONTEXT_NAMES = os.environ.get('RENUT_LIVENESS_CONTEXT_NAMES', '1') != '0'
# renut-ultimate (2026-12-10, game-code idea 132; docs/game-code-ideas.md): imports whose host code runs no guest code at
# all (no callback, no APC or DPC, no alertable wait: checked in Renut's sources, e.g. KfLowerIrql only stores the
# IRQL byte) read their parameters and r1, r2, r13, not the non-volatile registers the other imports are given for a
# guest callback that would save them: a copy then need not store a dirty r14-r31, f14-f31 or v14-v31 / v64-v127
# before a critical section, a spin lock, an IRQL change or a TLS read. The alertable waits, RtlRaiseException and
# the bug checks are not in the list. RENUT_LIVENESS_PURE_IMPORTS=0: the non-volatile registers read, as before.
PURE_IMPORTS = frozenset('''KeAcquireSpinLockAtRaisedIrql KeReleaseSpinLockFromRaisedIrql KfAcquireSpinLock
KfReleaseSpinLock KeRaiseIrqlToDpcLevel KfLowerIrql KfRaiseIrql RtlEnterCriticalSection RtlTryEnterCriticalSection
RtlLeaveCriticalSection KeTlsGetValue KeTlsSetValue KeGetCurrentProcessType RtlCompareMemoryUlong RtlInitAnsiString
RtlNtStatusToDosError KeSetEvent NtSetEvent NtClearEvent NtReleaseSemaphore NtAllocateVirtualMemory NtFreeVirtualMemory
MmFreePhysicalMemory NtFlushBuffersFile'''.split())
PURE_IMPORT_ARGS = os.environ.get('RENUT_LIVENESS_PURE_IMPORTS', '1') != '0'


def context_import(name):
    """An import whose host code may hand the caller's whole context on (or capture it): it reads everything."""
    bare = name[len('__imp__'):] if name.startswith('__imp__') else name
    if CONTEXT_NAMES and bare in ARGS_ONLY_IMPORTS:
        return False
    return bool(CONTEXT_IMPORT.search(bare))
_import_use = None


# What an import may take when tools/import_reads.py does not know it (DbgPrint): no import of the table reads a float or
# a vector register, and a variable argument list goes through the general ones.
GENERAL_ARGUMENTS = sum(1 << n for n in range(3, 11))


def taken_arguments(roots, parsed, leftovers):
    """{function: the argument registers it takes from its caller} of the functions `roots` and what they call directly:
    those that its own instructions, an import it calls or a function it calls directly may read before anything wrote
    them. A call through a pointer adds nothing (the 'entry' table lets one read what any function a pointer can reach
    reads). parsed: {function: nodes}; leftovers: per node what some call left garbage in."""
    out, calls, callers = {}, {}, collections.defaultdict(set)
    todo = [a for a in roots if a in parsed]
    while todo:
        addr = todo.pop()
        if addr in out:
            continue
        out[addr], calls[addr] = 0, []
        for node, state, g in zip(parsed[addr], lds_forward(parsed[addr]), leftovers[addr]):
            given = state & ~g & ARGUMENTS
            out[addr] |= node.use & ~conventional(node) & state & ARGUMENTS
            if node.hook and not node.indirect:
                out[addr] |= conventional(node) & given & GENERAL_ARGUMENTS
            for callee, known in ((node.call,) if node.call else ()) + tuple(node.extra):
                own, originals = (0, (callee,)) if known else hook_known().get(callee, (0, (callee,)))
                out[addr] |= own & given
                for c in originals:
                    if c in parsed:
                        calls[addr].append((c, given))
                        callers[c].add(addr)
                        todo.append(c)
    work = set(out)
    while work:
        addr = work.pop()
        new = out[addr]
        for callee, given in calls[addr]:
            new |= out[callee] & given
        if new != out[addr]:
            out[addr] = new
            work |= callers[addr]
    return out


def import_mask(regs):
    """The mask of tools/import_reads.py's register names (those the masks hold: general, float, vector, CR, CTR)."""
    m = 0
    for r in regs:
        k = re.match(r'^([rfv])(\d+)$', r)
        if k:
            m |= {'r': R, 'f': F, 'v': V}[k.group(1)](int(k.group(2)))
        elif re.match(r'^cr[0-7]$', r):
            m |= CR(int(r[2]))
        elif r == 'ctr':
            m |= CTR
        elif r == 'xer':
            m |= XER  # (game-code idea 124)
    return m


def import_use(name):
    """Game-code idea 105: what a call of the named host function reads (HOOK_USE unless an import whose reads
    tools/import_reads.py knows)."""
    global _import_use
    if _import_use is None:
        _import_use = {}
        if IMPORT_ARGS and HOOKS_ABI:
            import import_reads
            for imp, regs in import_reads.import_reads(ROOT).items():
                if regs is not None and not context_import(imp):
                    bare = imp[len('__imp__'):] if imp.startswith('__imp__') else imp
                    keep = ((R(1) | R(2) | R(13)) if PURE_IMPORT_ARGS and bare in PURE_IMPORTS  # (game-code idea 132)
                            else HOOK_USE & ~IMPORT_VOLATILE)
                    _import_use[imp] = keep | import_mask(regs)
    return _import_use.get(name, HOOK_USE)


# renut-ultimate (2026-12-10, game-code idea 107; docs/game-code-ideas.md): the same for a call of a guest function the
# sources hook (written `sub_X(ctx, base)`, its callee unknown to the analysis): what every hook form naming X reads
# (tools/import_reads.py's hook_reads: Renut's typed D3D hooks their parameters, a raw hook's body its ctx registers and
# the BANJO_RENUT_YIELD sides it runs), plus what X's guest original reads (the hooks run it when Renut's renderer is
# off), plus the non-volatile registers. 354 of the 368 hooked addresses (the rest, and any address another hook form
# names, keep HOOK_USE). RENUT_LIVENESS_HOOK_ARGS=0: every hook HOOK_USE, as before.
HOOK_ARGS = os.environ.get('RENUT_LIVENESS_HOOK_ARGS', '1') != '0'
SITE_AFTER = os.environ.get('RENUT_LIVENESS_SITE_AFTER', '1') != '0'  # game-code idea 119: each site's after mask
_hook_known = None


def hook_known():
    """{hooked guest address: (the hook's own reads as a mask, the guest originals whose reads count too)}."""
    global _hook_known
    if _hook_known is None:
        _hook_known = {}
        if HOOK_ARGS and HOOKS_ABI:
            import import_reads
            for a, v in import_reads.hook_reads(ROOT).items():
                if v is not None:
                    _hook_known[a] = ((HOOK_USE & ~IMPORT_VOLATILE) | import_mask(v[0]), tuple(sorted(v[1])))
    return _hook_known


def hook_mask(callee, ue, fallback):
    """What a call of the hooked guest function `callee` reads (fallback when its hooks are not known); ue: the
    upward-exposed reads so far (a guest original not parsed reads everything)."""
    k = hook_known().get(callee)
    if k is None:
        return fallback
    m = k[0]
    for g in k[1]:
        m |= ue.get(g, ALL)
    return m


# sasrt-nx (2026-11-12, stage 1c): the exit side of the same convention. A function entered through a pointer (its
# address outside direct calls) or by no direct call at all returns to a caller that follows the convention: after the
# return it reads no volatile register but a result: v0, v5-v13, v32-v63, r0, r5-r12, f0 and f5-f13 are then dead
# at its exit (LiveOut; r3/r4, f1-f4 and v1-v4 kept as results, with a margin); a direct callee's LiveOut stays what its
# callers read (tools/localize_native.py's write-backs and the guard's skip set take this LiveOut for r/f too).
# SASRT_REG_LIVENESS_EXIT_ABI=0: everything live there, as before.
EXIT_ABI = os.environ.get('SASRT_REG_LIVENESS_EXIT_ABI', '0') != '0'  # nfsmw-nx: OFF by default (HOOKS_ABI above)
EXIT_DEAD = (SCRATCH_V | sum(V(n) for n in range(5, 14)) | R(0) | sum(R(n) for n in range(5, 13)) | F(0)
             | sum(F(n) for n in range(5, 14)) | CR_CTR_VOLATILE) if EXIT_ABI else 0  # (CR / CTR: idea 89)
EXIT_MARGIN = (R(4) | F(2) | F(3) | F(4) | V(2) | V(3) | V(4)) if EXIT_ABI else 0  # game-code idea 129 (checked)
REG = re.compile(r'(?<![\w])([rfv])(\d+)(?![\w])')


def regs(text):
    m = 0
    for kind, n in REG.findall(text):
        n = int(n)
        if kind == 'r' and n < 32:
            m |= R(n)
        elif kind == 'f' and n < 32:
            m |= F(n)
        elif kind == 'v' and n < 128:
            m |= V(n)
    return m


def reg_names(mask):
    out = []
    for b in range(NBITS):
        if mask >> b & 1:
            out.append('r%d' % b if b < 32 else 'f%d' % (b - 32) if b < 64 else 'v%d' % (b - 64) if b < 192 else
                       'cr%d' % (b - 192) if b < 200 else 'ctr' if b == 200 else 'xer')
    return out


# renut-ultimate (2026-12-09, game-code idea 89): the CR fields and CTR of one guest instruction.
CR_FIELD = re.compile(r'^cr([0-7])$')
CR_BIT = re.compile(r'^(?:4\*cr([0-7])\+)?(lt|gt|eq|so|un)$')
COMPARES = {'cmpw', 'cmpwi', 'cmplw', 'cmplwi', 'cmpd', 'cmpdi', 'cmpld', 'cmpldi', 'cmp', 'cmpi', 'cmpl', 'cmpli',
            'fcmpu', 'fcmpo'}
CR_LOGIC = {'crand', 'crandc', 'creqv', 'crnand', 'crnor', 'cror', 'crorc', 'crxor', 'crset', 'crclr', 'crnot', 'crmove'}
FPSCR_RECORD = {'mffs', 'mtfsf', 'mtfsfi', 'mtfsb0', 'mtfsb1'}
BRANCH_COND = re.compile(r'^b(eq|ne|lt|gt|le|ge|so|ns|un|nu|nl|ng)(lr|ctr)?(l)?(a)?$')
BRANCH_DEC = re.compile(r'^bd(nz|z)([tf])?(lr)?(l)?(a)?$')


def _cr_bit_field(op):
    """The CR field a condition-bit operand names (`4*cr6+eq`, `eq`: cr0, a bit number), or None."""
    m = CR_BIT.match(op)
    if m:
        return int(m.group(1) or 0)
    return int(op) // 4 if op.isdigit() and int(op) < 32 else None


def _fxm_fields(op):
    """The CR fields of an mtcrf / mfocrf field mask (0x80: cr0), or all of them when it does not parse."""
    try:
        fxm = int(op, 0)
    except ValueError:
        return CR_ALL
    return sum(CR(n) for n in range(8) if fxm & (0x80 >> n))


def cr_ctr_defuse(mn, ops):
    """(written, read) CR-field and CTR bits of one guest instruction. A form this table does not know reads them
    all if it is a branch; the rest of the instructions do not touch them (a form lds.defuse does not know reads
    ALL anyway)."""
    if not CR_CTR:
        return 0, 0
    base = mn.rstrip('+-')
    record = base.endswith('.')
    base = base.rstrip('.')
    w = r = 0
    if record:
        if base.startswith('v'):
            w |= CR(6)                                    # vcmp*. : cr6
        elif base.startswith('f') or base in FPSCR_RECORD:
            w |= CR(1)                                    # float record forms: cr1
        else:
            w |= CR(0)                                    # integer record forms, stwcx. / stdcx.: cr0
    if base in COMPARES:
        m = CR_FIELD.match(ops[0]) if ops else None
        w |= CR(int(m.group(1)) if m else 0)
    elif base == 'mtcr':
        w |= CR_ALL
    elif base in ('mtcrf', 'mtocrf'):
        w |= _fxm_fields(ops[0]) if ops else CR_ALL
        if not ops:
            r |= CR_ALL
    elif base == 'mfcr':
        r |= CR_ALL
    elif base == 'mfocrf':
        r |= _fxm_fields(ops[1]) if len(ops) > 1 else CR_ALL
    elif base in ('mcrf', 'mcrfs', 'mcrxr'):
        m = CR_FIELD.match(ops[0]) if ops else None
        if m:
            w |= CR(int(m.group(1)))
        else:
            r |= CR_ALL
        s = CR_FIELD.match(ops[1]) if base == 'mcrf' and len(ops) > 1 else None
        if base == 'mcrf':
            r |= CR(int(s.group(1))) if s else CR_ALL
    elif base in CR_LOGIC:
        # one bit of the destination field changes: it reads that field too
        for op in ops:
            f = _cr_bit_field(op)
            r |= CR(f) if f is not None else CR_ALL
    elif base == 'mtctr' or (base == 'mtspr' and ops and ops[0] in ('9', 'ctr')):
        w |= CTR
    elif base == 'mfctr' or (base == 'mfspr' and len(ops) > 1 and ops[1] in ('9', 'ctr')):
        r |= CTR
    elif base.startswith('b'):
        if base in ('b', 'ba', 'bl', 'bla', 'blr', 'blrl'):
            pass
        elif base in ('bctr', 'bctrl'):
            r |= CTR
        else:
            c = BRANCH_COND.match(base)
            d = BRANCH_DEC.match(base)
            if c:
                m = CR_FIELD.match(ops[0]) if ops else None
                r |= CR(int(m.group(1)) if m else 0)
                if c.group(2) == 'ctr':
                    r |= CTR
            elif d:
                r |= CTR
                w |= CTR
                if d.group(2):
                    f = _cr_bit_field(ops[0]) if ops else None
                    r |= CR(f) if f is not None else CR_ALL
            else:
                r |= CR_ALL | CTR                         # bc / bclr / bcctr and anything else: everything
    if XER:  # game-code idea 124: the carry bit (SO / OV: see XER_LIVE)
        if base in CA_WRITE or (base == 'mtspr' and ops and ops[0] in ('1', 'xer')):
            w |= XER
        if base in CA_READ or (base == 'mfspr' and len(ops) > 1 and ops[1] in ('1', 'xer')):
            r |= XER
        if SO_SETTERS.match(mn.rstrip('+-')):
            r |= XER  # (an overflow-recording form: xer_so_constant refuses the tree anyway)
    return w, r


# Vector instructions that write their first operand and read the others (the forms of this game's tree, 2026-11-12).
VPURE = set('''vspltw128 vmulfp128 vmaddfp vor128 vpermwi128 vnmsubfp vsel vmsum3fp128 vsubfp128 vperm128 vspltisw128
vaddfp128 vcmpeqfp128 vrsqrtefp128 vmrghw128 vmrglw128 vxor128 vcsxwfp128 vor vslw128 vmsum4fp128 vsldoi128 vcmpgtfp128
vcmpeqfp vand128 vcmpequw128 vrefp vandc128 vcfpsxws128 vmaxfp128 vminfp128 vspltw vupkhsb128 vavgub vupklsb128 vsubsws
vrefp128 vsplth vcmpgefp128 vmrghh vcuxwfp128 vexptefp128 vspltisw vsubfp vpkswss128 vmaxsw vaddshs vadduwm vrfin128
vaddfp vsraw128 vsldoi vadduws vmrglb vlogefp128 vsububs vsrw128 vpkshus vmrghb vrsqrtefp vsl vsr vcfpuxws128 vperm
vrfim128 vpkshus128 vcmpgtfp vpkuhum128 vrfiz128 vcmpbfp128 vmrglh vcfux vcfsx vctuxs vsubuws vslw vminfp vspltisb
vmaxfp vcmpgtuw vrlw128 vcmpequw vspltb vslb vrfiz vrfin vrfim vcmpgefp vand vavguw vxor vnor vnor128 vandc'''.split())
VLOAD_FULL = {'lvx', 'lvx128', 'lvxl', 'lvxl128', 'lvsl', 'lvsl128', 'lvsr', 'lvsr128'}
# renut-ultimate (2026-12-10, game-code idea 126's check; docs/game-code-ideas.md): forms the generator writes as a
# whole 16-byte store computed from the listed operands only (checked against the generated code: the left / right
# loads zero-fill the rest; the merges, packs, unpacks, integer adds, compares, min / max, averages and shifts read
# their sources), so they do not read their destination. They had read it, which made sub_8250B1B8 and sub_82759780
# read v0 and v5-v13 on entry through their lvlx / vmrghw and, by idea 91's check, every indirect call read them.
# vupkd3d128 too (its forms build a temporary from the source and copy it whole); vrlimi128 does read its
# destination and stays out. RENUT_LIVENESS_VPURE_MORE=0: as before.
VPURE_MORE = frozenset('''vslh vadduhm vsrah vsubshs vspltish vmrghw vsubuhm vupkhsh vmaxsh vmrglw vupklsh vctsxs
vcmpgtuh vminsh vaddsws vupkhsb vaddubm vpkswss vcmpgtsh vsraw vcmpgtsw vupklsb vsrw vaddsbs vcmpequh vpkshss vrlh vavguh
vminsw vsrh vpkswus vcmpgtub vaddubs vavgsw vupkd3d128 vavgsh vsububm vcmpequb'''.split())
# Port 1039 (clos2-nx f2409c32b, burnout-nx, 2026-12-25): more of the kind, each checked in the generator (sdk/src/codegen/builders/
# vector.cpp): a whole store, or all four lanes, of a value made of the operands listed, with and without the 128 in the name.
if lds.MORE_FORMS:
    VPURE_MORE |= {'vrfip', 'vrfip128', 'vsubuwm', 'vsro', 'vsro128', 'vslo', 'vslo128', 'vlogefp', 'vexptefp'}
VLOAD_LR = frozenset('lvlx lvlx128 lvlxl lvlxl128 lvrx lvrx128 lvrxl lvrxl128'.split())
if os.environ.get('RENUT_LIVENESS_VPURE_MORE', '1') != '0':
    VPURE |= VPURE_MORE
    VLOAD_FULL |= VLOAD_LR
# Port 1266 (MPayne3-nx, maafeu, 2026-12-26): what port 1039 leaves of that port's list. vpkuwus stores all 16 bytes from the
# listed operands (build_vpkuwus, through a temporary), and the element loads are generated as lvx (all four go to build_lvx:
# the whole 16 bytes). None of them is in Beautiful Katamari's tree. tools/liveness_unknown_forms.py lists the forms of a
# tree these tables do not know. RENUT_LIVENESS_PACK_FORMS=0: as before.
PACK_FORMS = os.environ.get('RENUT_LIVENESS_PACK_FORMS', '1') != '0'
if PACK_FORMS:
    VPURE |= {'vpkuwus', 'vpkuwus128'}
    VLOAD_FULL |= {'lvebx', 'lvehx', 'lvewx', 'lvewx128'}


@functools.lru_cache(maxsize=None)  # port 1045: as leaf_dead_stores.defuse
def defuse(mn, operands):
    """(written, read) masks of one guest instruction, all banks; unknown forms read everything."""
    w, u = defuse_rfv(mn, operands)
    ops = [o.strip() for o in operands.split(',')] if operands.strip() else []
    cw, cu = cr_ctr_defuse(mn, ops)  # game-code idea 89
    return w | cw, u | cu


# renut-ultimate (2026-12-10, game-code idea 130; docs/game-code-ideas.md): only a service trap (types 20 and 26: the
# generator passes the trap instruction's immediate as ppc_trap's type) reads r3 / r4, for its debug string; the
# divide-by-zero checks (twllei rN,0 / twlgei rN,-1: type 0, 826 of them in Beautiful Katamari) and type 22 only log.
# TRAP_USE at every trap kept r3 and r4 live at each check. A register form (no immediate) keeps TRAP_USE.
# RENUT_LIVENESS_TRAP_TYPES=0: TRAP_USE at every trap, as before.
TRAP_TYPES = os.environ.get('RENUT_LIVENESS_TRAP_TYPES', '1') != '0'
SERVICE_TRAPS = (20, 26)
TRAP_CALL = re.compile(r'ppc_trap\(ctx, base, (\d+)\)')


def trap_use(base, operands):
    """What a trap instruction reads besides its register operands (TRAP_USE for a service trap)."""
    if not TRAP_TYPES or not base.endswith('i'):
        return TRAP_USE
    imm = operands.split(',')[-1].strip() if operands.strip() else ''
    try:
        return TRAP_USE if int(imm, 0) in SERVICE_TRAPS else 0
    except ValueError:
        return TRAP_USE


def trap_line_use(line):
    """The same for a generated line's `ppc_trap(ctx, base, N)` call."""
    m = TRAP_CALL.search(line)
    if not TRAP_TYPES or not m:
        return TRAP_USE
    return TRAP_USE if int(m.group(1)) in SERVICE_TRAPS else 0


# Batch 9, idea 5702 (2026-12-27): `mr r8,r8` (a hint to the 360's processor; 698 in Beautiful Katamari, nearly all in the heap's
# functions) puts a register into itself: it neither reads nor writes one, so what the caller left in r8 is not asked for by every call
# from which the heap can be reached. The record form (`mr.`) does compare the register: read. RENUT_LIVENESS_SELF_MOVE=0: a read, as before.
SELF_MOVE = os.environ.get('RENUT_LIVENESS_SELF_MOVE', '1') != '0'
SELF_MOVES = {'mr', 'or', 'fmr', 'vor', 'vor128', 'vmr', 'vmr128'}
# Idea 5705: a trap whose condition is "always" (TO = 31: `twi 31,r0,22`) compares nothing: its register is no operand, and the generated
# ppc_trap call does not look at it. RENUT_LIVENESS_TRAP_ALWAYS=0: a read of it, as before.
TRAP_ALWAYS = os.environ.get('RENUT_LIVENESS_TRAP_ALWAYS', '1') != '0'


def defuse_rfv(mn, operands):
    """(written, read) of the general, float and vector registers."""
    base = mn.rstrip('.').rstrip('+-')
    ops = [o.strip() for o in operands.split(',')] if operands.strip() else []
    if SELF_MOVE and base in SELF_MOVES and not mn.endswith('.') and len(ops) > 1 and len(set(ops)) == 1:
        return 0, 0
    if TRAP_ALWAYS and base in ('twi', 'tdi', 'tw', 'td') and len(ops) == 3 and ops[0] == '31':
        return 0, trap_use(base, operands)
    if lds.TRAPS.match(base) or base == 'trap':
        # sasrt-nx (2026-11-12): a trap reads its operands; ppc_trap itself only logs (TRAP_USE: r3 / r4 for the
        # service traps' string). leaf_dead_stores.py says ALL, which made every function with a divide-by-zero check
        # read every register.
        return 0, regs(operands) | trap_use(base, operands)  # (game-code idea 130)
    if base == 'nand' and len(ops) == 3:
        # renut-ultimate (2026-12-09): nand rA,rS,rB, the one integer form leaf_dead_stores.py's table lacks (it read
        # everything: with game-code idea 89 the CR fields and CTR too, in every function that reaches it on entry).
        return regs(ops[0]), regs(ops[1] + ',' + ops[2])
    w, u = lds.defuse(mn, operands)
    if u == lds.ALL:
        u = ALL
    if base.startswith('v') and ops:
        d = regs(ops[0]) & VMASK
        rest = regs(','.join(ops[1:]))
        if base in VPURE:
            return w | d, u | rest
        return w | d, u | rest | d
    if base in lds.VLOADS and ops:
        d = regs(ops[0]) & VMASK
        return (w | d, u) if base in VLOAD_FULL else (w | d, u | d)
    if base.startswith('stv') and ops:
        return w, u | (regs(ops[0]) & VMASK)
    if base == 'mfvscr' and ops:
        return w | (regs(ops[0]) & VMASK), u
    if base == 'mtvscr' and ops:
        return w, u | (regs(ops[0]) & VMASK)
    return w, u


SAVE_NAME = re.compile(r'^__(save|rest)(vmx|gprlr|fpr)_(\d+)$')


def save_helper(name):
    """(use, defn) of a save / restore helper call by its name: the registers it saves (reads) or restores (writes)."""
    m = SAVE_NAME.match(name)
    use = R(0) | R(11) | R(12)
    if not m:
        return ALL, 0
    kind, bank, n = m.group(1), m.group(2), int(m.group(3))
    if bank == 'gprlr':
        rs = sum(R(k) for k in range(n, 32))
    elif bank == 'fpr':
        rs = sum(F(k) for k in range(n, 32))
    else:
        rs = sum(V(k) for k in range(n, 32 if n < 32 else 128))
    return (use | rs, 0) if kind == 'save' else (use, 0)  # (a restore writes them: no kill claimed, conservative)


# parse_function of leaf_dead_stores.py, with this file's masks: the same text with two changes (an indirect call reads
# INDIRECT_USE, a trap everything; a save / restore helper what its name says). Asserted so a change there is noticed.
_SRC = inspect.getsource(lds.parse_function)
_OLD_INDIRECT = ("                if 'REX_CALL_INDIRECT' in line or 'REX_PROMOTED' in line or 'ppc_trap' in line:\n"
                 "                    node.use = ALL\n")
_NEW_INDIRECT = ("                if 'ppc_trap' in line:\n"
                 "                    node.use |= trap_line_use(line)\n"
                 "                elif 'REX_CALL_INDIRECT' in line or 'REX_PROMOTED' in line:\n"
                 "                    if node.own is None:\n"
                 "                        node.own = node.use\n"
                 "                    node.use |= INDIRECT_USE\n"
                 "                    node.indirect = True\n")


class NodeX(lds.Node):
    """leaf_dead_stores.Node with two more fields: the instruction makes an indirect (or promoted) call (stage 1d);
    the promoted call's other targets after the first ((address, known) each; the first is node.call)."""
    __slots__ = ('indirect', 'extra', 'own', 'hook', 'given')

    def __init__(self, use, defn):
        super().__init__(use, defn)
        self.indirect = False
        self.extra = ()
        self.own = None  # game-code idea 91: the instruction's own reads, without the indirect callee's
        self.hook = False  # game-code idea 91: a call of a named function the analysis does not parse
        self.given = 0  # idea 5703: the unnamed arguments it stores


_OLD_SAVE = ("                    if SAVE_HELPERS.match(name):\n"
             "                        node.use |= R(0) | R(11) | R(12)\n")
_NEW_SAVE = ("                    if SAVE_HELPERS.match(name):\n"
             "                        node.use |= save_helper(name)[0]\n")
assert _SRC.count(_OLD_INDIRECT) == 1 and _SRC.count(_OLD_SAVE) == 1, 'leaf_dead_stores.parse_function changed'
_ns = dict(lds.__dict__)
_OLD_NAMED = ("                    else:\n"
              "                        node.use = ALL\n")
_NEW_NAMED = ("                    else:\n"
              "                        if node.own is None:\n"
              "                            node.own = node.use\n"
              "                        node.hook = (node.hook or 0) | import_use(name)  # (game-code idea 105)\n"
              "                        node.use |= node.hook\n")
assert _SRC.count(_OLD_NAMED) == 1, 'leaf_dead_stores.parse_function changed (named calls)'
_SRC = _SRC.replace(_OLD_NAMED, _NEW_NAMED)
# renut-ultimate (2026-12-09, game-code idea 91): setjmp and longjmp read no CR field or CTR. A longjmp discards every
# register but its two arguments (the context comes back from the jmp_buf); a setjmp's snapshot only serves the
# second return to the same point, where a field is needed exactly when it is live after the call (which the
# liveness carries on its own). They read everything else as before.
_OLD_LONGJMP = ("                if 'ppc_longjmp(' in line:\n"
                "                    node.use = ALL\n")
_OLD_SETJMP = ("                if 'ppc_setjmp(' in line:\n"
               "                    node.use = ALL\n")
assert _SRC.count(_OLD_LONGJMP) == 1 and _SRC.count(_OLD_SETJMP) == 1, 'leaf_dead_stores.parse_function changed (jmp)'
# renut-ultimate (2026-12-10, game-code idea 126's check): every register, not only the CR fields and CTR. The
# snapshot is a host copy (`env = ctx` before ppc_setjmp, `ctx = env` on its second return): no guest memory holds
# it, so a register matters to it exactly when it is live after the call. A setjmp reads r3 (the jmp_buf's key), a
# longjmp r3 and r4. sub_828AE568's setjmp had made every register read on entry by a chain of 21 calls from a
# function a pointer reaches, so idea 126's check kept nothing. RENUT_LIVENESS_JMP_ARGS=0: idea 91's form.
JMP_ARGS = os.environ.get('RENUT_LIVENESS_JMP_ARGS', '1') != '0'
_SRC = _SRC.replace(_OLD_LONGJMP, _OLD_LONGJMP.replace('node.use = ALL', 'node.use = LONGJMP_USE'))
_SRC = _SRC.replace(_OLD_SETJMP, _OLD_SETJMP.replace('node.use = ALL', 'node.use = SETJMP_USE'))
# (and a mid-asm hook that takes a CR field or CTR by reference reads it: none in Beautiful Katamari)
_OLD_HOOK_REGS = '                    node.use |= regs(line[h.end():])  # the registers it takes by reference\n'
assert _SRC.count(_OLD_HOOK_REGS) == 1, 'leaf_dead_stores.parse_function changed (mid-asm hooks)'
_SRC = _SRC.replace(_OLD_HOOK_REGS, _OLD_HOOK_REGS.replace('regs(line[h.end():])', 'regs(line[h.end():]) | hook_cr_ctr(line[h.end():])'))


def hook_cr_ctr(text):
    """The CR fields and CTR a mid-asm hook's arguments name (game-code idea 89)."""
    m = 0
    for n in re.findall(r'(?<![\w.])cr([0-7])(?![\w])', text):
        m |= CR(int(n))
    m |= XER if re.search(r'(?<![\w.])xer(?![\w])', text) else 0  # (game-code idea 124)
    return m | (CTR if re.search(r'(?<![\w.])ctr(?![\w])', text) else 0)


GUEST_COMMENT = re.compile(r'^\s*// ([a-z][a-z0-9.]*[+-]?)(?:\s+(\S.*?))?\s*$')
MTXER_TAIL_OK = re.compile(r'^(?:l[a-z]+|mt[a-z]+|nop)$')


def xer_so_constant(bodies):
    """Game-code idea 124's check: (True, '') when no instruction of the tree can set XER's summary-overflow bit
    before a compare, a record form or a call sees it: no overflow-recording form anywhere, and every mtxer (mtspr 1)
    followed only by loads and moves to special registers up to its function's return. Else (False, why)."""
    for addr, (_, lines) in bodies.items():
        after_mtxer = None
        for line in lines:
            m = GUEST_COMMENT.match(line)
            if not m:
                continue
            mn, ops = m.group(1).rstrip('+-'), (m.group(2) or '')
            if SO_SETTERS.match(mn):
                return False, '%08X has %s' % (addr, mn)
            if after_mtxer is not None:
                if mn in ('blr', 'blr.'):
                    after_mtxer = None
                elif not MTXER_TAIL_OK.match(mn):
                    return False, '%08X: %s after its mtxer' % (addr, mn)
            if mn == 'mtxer' or (mn == 'mtspr' and ops.split(',')[0].strip() in ('1', 'xer')):
                after_mtxer = addr
        if after_mtxer is not None:
            return False, '%08X: no return after its mtxer' % addr
    return True, ''


_ns.update(TRAP_USE=TRAP_USE, ALL=ALL, regs=regs, defuse=defuse, R=R, INDIRECT_USE=INDIRECT_USE, save_helper=save_helper,
           HOOK_USE=HOOK_USE, Node=NodeX, CR_CTR_ALL=CR_ALL | CTR | XER, hook_cr_ctr=hook_cr_ctr, import_use=import_use)
_ns.update(trap_line_use=trap_line_use)  # (game-code idea 130)
_ns.update(SETJMP_USE=(R(3) if JMP_ARGS else ALL & ~(CR_ALL | CTR | XER)),
           LONGJMP_USE=(R(3) | R(4) if JMP_ARGS else ALL & ~(CR_ALL | CTR | XER)))  # (idea 126's check)
exec(compile(_SRC.replace(_OLD_INDIRECT, _NEW_INDIRECT).replace(_OLD_SAVE, _NEW_SAVE), lds.__file__, 'exec'), _ns)
parse_function = _ns['parse_function']
# renut-ultimate (port 121): the base's parse_function marks a call inside a mid-asm hook's block as reading ALL
# (leaf_dead_stores.hook_block): compiled again in this namespace so that ALL is this file's (vector registers too).
exec(compile(inspect.getsource(lds.hook_block), lds.__file__, 'exec'), _ns)


# Batch 9, idea 5706 (2026-12-27): a condition-register instruction (`cror 4*cr1+eq,lt,4*cr6+eq`) writes one bit of its field and leaves the
# other three: no read of the field, and no whole write of it either. A bit read that an instruction in front of it in the same straight run
# wrote comes from there, not from the function's entry. Before, two vector routines (829E05B8, 829E0978) "read" cr1 of whoever came before
# them, and cr1 was live at 16,215 of Beautiful Katamari's returns. RENUT_LIVENESS_CR_BITS=0: the whole field read, as before.
CR_BITS = os.environ.get('RENUT_LIVENESS_CR_BITS', '1') != '0'
CR_ONE_BIT = re.compile(r'^(?:4\*cr([0-7])\+)?(lt|gt|eq|so|un)$')


def cr_bit(op):
    m = CR_ONE_BIT.match(op)
    return (int(m.group(1) or 0), 'so' if m.group(2) == 'un' else m.group(2)) if m else None


def narrow_cr_bits(nodes, comments):
    """Takes out of the nodes' reads the CR fields a condition-register instruction does not read (idea 5706)."""
    into = [0] * len(nodes)
    for i, node in enumerate(nodes):
        for t in node.succ:
            into[t] += 1 if t == i + 1 else 2          # 1: reached from the instruction in front of it alone
    known = set()                                      # the bits written in this straight run
    for i, (node, (mn, ops)) in enumerate(zip(nodes, comments)):
        if into[i] != 1 or i == 0 or node.call or node.indirect:
            known = set()
        base = mn.rstrip('+-').rstrip('.')
        if base in CR_LOGIC and base != 'crmove' and base != 'crnot' and len(ops) == 3 or base in ('crmove', 'crnot') and len(ops) == 2 or \
                base in ('crset', 'crclr') and len(ops) == 1:
            bits = [cr_bit(op) for op in ops]
            if all(bits) and not node.call and not node.indirect:
                fields = {b[0] for b in bits[1:] if b not in known}
                node.use = (node.use & ~CR_ALL) | sum(CR(f) for f in fields)
                node.defn &= ~CR(bits[0][0]) if bits[0][0] in fields else ALL
                known.add(bits[0])
                continue
        w = node.defn & CR_ALL
        if w:
            known = {b for b in known if not w & CR(b[0])}


# Idea 5703 (2026-12-27; off: a convention, see below): a function with unnamed arguments puts every argument register it has no name for
# (r4 or later up to r10) into its home slot in the caller's frame, in one run at its very start, before it knows how many were given. They
# are arguments: what a call left in such a register is none (idea 271 says so of a call through a pointer already). The words such a
# function then stores for arguments nobody gave differ from the game's own garbage; va_arg never gets to them unless a format string asks
# for more than was given. RENUT_LIVENESS_UNNAMED_ARGS=1: arguments; 0 (as before): reads of whatever is there.
UNNAMED_ARGS = os.environ.get('RENUT_LIVENESS_UNNAMED_ARGS', '0') != '0'
HOME_STORE = re.compile(r'^r(\d+)$')


def unnamed_arguments(nodes, comments):
    """{node index: register mask} of the home stores of a function with unnamed arguments: a run rN .. r10 at 16 + 8 (N - 3) off r1 as it
    came in, in the function's first straight run, each register as it came in too."""
    into = [0] * len(nodes)
    for node in nodes:
        for t in node.succ:
            into[t] += 1
    found, written = {}, 0
    for i, (node, (mn, ops)) in enumerate(zip(nodes, comments)):
        if i and into[i] != 1 or written & R(1) or node.call or node.indirect:
            break
        m = HOME_STORE.match(ops[0]) if mn == 'std' and len(ops) == 2 else None
        if m and 4 <= int(m.group(1)) <= 10 and ops[1] == '%d(r1)' % (16 + 8 * (int(m.group(1)) - 3)) and not written & R(int(m.group(1))):
            found[int(m.group(1))] = i
        written |= node.defn
    low = min(found, default=99)
    if low > 10 or set(found) != set(range(low, 11)):
        return {}
    return {i: R(n) for n, i in found.items()}


# Batch 9, idea 5707 (2026-12-27): a guest C++ throw does not come back. The C runtime's _CxxThrowException raises an exception record
# whose code is E06D7363 and whose flags say "not continuable": the 360 unwinds to a handler or ends the title. Neither does a function come
# back whose every way ends in such a call. Nothing is read "behind" one: 72 container functions check their length first (`if (n > max)
# throw;` then `r4 * 8`), and the r4 they read stands there for the way that did not throw; by the flow of the text it was live behind the
# throw, so behind everything a throw can reach, and with that at the return of most functions. RENUT_LIVENESS_NO_RETURN=0: such a call falls through, as before.
NO_RETURN = os.environ.get('RENUT_LIVENESS_NO_RETURN', '1') != '0'
CXX_CODE, NOT_CONTINUABLE = 0xE06D7363, 1


def built_addresses(comments):
    """The constants a function builds by lis + addi, in one straight look at its text."""
    hi, out = {}, set()
    for mn, ops in comments:
        if mn == 'lis' and len(ops) == 2:
            try:
                hi[ops[0]] = int(ops[1], 0) << 16
            except ValueError:
                hi.pop(ops[0], None)
            continue
        if mn == 'addi' and len(ops) == 3 and ops[1] in hi:
            try:
                out.add((hi[ops[1]] + int(ops[2], 0)) & 0xFFFFFFFF)
            except ValueError:
                pass
        if ops:
            hi.pop(ops[0], None)
    return out


def throw_functions(bodies, image, image_base, comments_of):
    """The functions that raise a C++ exception that cannot be continued: they build the address of a record template whose first words are
    E06D7363 and 1, and call (themselves or one call down) the kernel's RtlRaiseException."""
    def word(a):
        o = a - image_base
        return struct.unpack_from('>I', image, o)[0] if 0 <= o <= len(image) - 4 else 0

    raising = {a for a, (_, lines) in bodies.items() if any('__imp__RtlRaiseException(ctx, base)' in l for l in lines)}
    out = set()
    for a, (_, lines) in bodies.items():
        callees = {int(m.group(2), 16) for l in lines if 'sub_' in l for m in lds.CALL.finditer(l)}
        if not callees & raising and a not in raising or len(lines) > 400:
            continue
        if any(word(c) == CXX_CODE and word(c + 4) & NOT_CONTINUABLE for c in built_addresses(comments_of(lines))):
            out.add(a)
    return out


def cut_no_return(parsed, seeds):
    """Ends the way behind every call of a function that never comes back (seeds, and those whose every way ends in one). Returns them."""
    callers = collections.defaultdict(set)
    for addr, nodes in parsed.items():
        for node in nodes:
            if node.call and not node.extra and not node.indirect:
                callers[node.call[0]].add(addr)
    gone, work = set(seeds), set()
    for a in seeds:
        work |= callers[a]
    cut = 0
    while work:
        addr = work.pop()
        nodes = parsed[addr]
        for node in nodes:
            if node.call and node.call[0] in gone and node.call[1] and not node.extra and not node.indirect and (node.succ or node.exit):
                node.succ, node.exit, node.tail = [], False, False
                cut += 1
        if addr in gone or not nodes:
            continue
        seen, todo = {0}, [0]
        while todo:
            node = nodes[todo.pop()]
            if node.exit:
                break
            for t in node.succ:
                if t not in seen:
                    seen.add(t)
                    todo.append(t)
        else:
            gone.add(addr)
            work |= callers[addr]
    return gone, cut


def const_ctr(comments, i):
    """The constant target of the indirect call / jump at instruction i (comments: (mnemonic, operands) per
    instruction), or None: mtctr rS, with rS = lis hi then addi / ori lo, all in the instructions just before."""
    src = None
    j = i - 1
    while j >= 0 and i - j <= 12:
        mn, ops = comments[j]
        if mn == 'mtctr' and len(ops) == 1:
            src = ops[0]
            break
        if mn.startswith('b') or (ops and ops[0] == 'r12' and False):
            return None
        j -= 1
    if src is None:
        return None
    lo = None
    j -= 1
    while j >= 0 and i - j <= 16:
        mn, ops = comments[j]
        if mn.startswith('b'):
            return None
        if ops and ops[0] == src:
            if lo is None and mn in ('addi', 'ori') and len(ops) == 3 and ops[1] == src:
                try:
                    v = int(ops[2], 0)
                except ValueError:
                    return None
                lo = v if mn == 'addi' else v & 0xFFFF
            elif lo is not None and mn == 'lis' and len(ops) == 2:
                try:
                    hi = int(ops[1], 0)
                except ValueError:
                    return None
                return ((hi << 16) + lo) & 0xFFFFFFFF
            else:
                return None
        j -= 1
    return None


def node_of_lines(lines):
    """For a function body's lines (with the instruction comments), the guest instruction index each line belongs to
    (None before the first): the node numbering of parse_function (one node per instruction comment)."""
    out = []
    cur = None
    for line in lines:
        if lds.COMMENT.match(line):
            cur = 0 if cur is None else cur + 1
        out.append(cur)
    return out


def tree_stamp(gen):
    """The generated tree's state: every *_recomp.N.cpp file's size and modification time (localize_native.py takes the
    analysis only for the tree it was made from)."""
    import glob
    parts = []
    for path in sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))):
        st = os.stat(path)
        parts.append('%s:%d:%d' % (os.path.basename(path), st.st_size, st.st_mtime_ns))
    return '|'.join(parts)


def tree_id(gen):
    """Which run of the code generator made this tree (batch 9, idea 602, 2026-12-27): its stamp file's text and time, which no later
    step touches. tree_stamp() above holds only until the next step rewrites a .cpp: right for localize_native.py, which runs straight
    after this file, never for tools/codegen_batch9.py, some forty steps on. '': no stamp file (nobody takes the table then)."""
    try:
        with open(os.path.join(gen, 'codegen.stamp'), 'rb') as f:
            text = f.read()
            return '%s:%d' % (hashlib.sha256(text).hexdigest()[:20], int(os.fstat(f.fileno()).st_mtime))
    except OSError:
        return ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--image', default=os.path.join(ROOT, 'out', 'renut_image.bin'))
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()

    # renut-ultimate (port 121): the base's leaf_dead_stores.py procedure. The guest functions the generator names are
    # analysed too and a call of one is a call edge (tools/dead_ctx_defs.py); gotos to the border stubs are followed to
    # their real target (parse_function's resolve_stubs).
    import dead_ctx_defs as dcd
    named = dcd.named_functions(a.gen)
    hooked_named = dcd.hooked_names(set(named))
    bodies = dcd.all_functions(a.gen, named)
    starts = set(bodies)
    taken = lds.address_taken(a.gen, a.image, starts, bodies)
    _ns['MID_ASM_HOOKS'] = lds.load_mid_asm_hooks(a.gen)  # (the copied parser reads its own namespace's)
    parsed = {addr: parse_function(lines) for addr, (_, lines) in bodies.items()}
    for addr, (_, lines) in bodies.items():
        dcd.fix_named_calls(parsed[addr], dcd.chunks_of(lines), named, hooked_named)
    def comments_of(lines):
        found = (lds.COMMENT.match(l) for l in lines)
        return [(c.group(1).rstrip('.'), [o.strip() for o in c.group(2).split(',')]) for c in found if c]

    if NO_RETURN:  # idea 5707
        value = lambda name: int(re.search(name + r'\s+0x([0-9A-Fa-f]+)', ''.join(open(p, encoding='utf-8').read() for p in glob.glob(
            os.path.join(a.gen, '*_pch.h')) + glob.glob(os.path.join(a.gen, '*_config.h')) + glob.glob(os.path.join(a.gen, '*_init.h')))).group(1), 16)
        with open(a.image, 'rb') as f:
            seeds = throw_functions(bodies, f.read(), value('REX_IMAGE_BASE'), comments_of)
        gone, cut = cut_no_return(parsed, seeds)
        print('reg_liveness: %d functions throw a C++ exception, %d never come back: %d calls with nothing behind them (idea 5707)' % (
            len(seeds), len(gone), cut))
    n_bits = n_given = 0
    for addr, (_, lines) in bodies.items():
        nodes = parsed[addr]
        if CR_BITS and any('\t// cr' in l and '// crc' not in l for l in lines):  # idea 5706
            before = [node.use for node in nodes]
            narrow_cr_bits(nodes, comments_of(lines))
            n_bits += sum(x != node.use for x, node in zip(before, nodes))
        if UNNAMED_ARGS and any('// std r10,72(r1)' in l for l in lines[:120]):  # idea 5703
            for i, m in unnamed_arguments(nodes, comments_of(lines)).items():
                nodes[i].given = m
                n_given += 1
    print('reg_liveness: %d condition-bit instructions read fewer fields (idea 5706); %d stores of unnamed arguments%s (idea 5703)' % (
        n_bits, n_given, '' if UNNAMED_ARGS else ' looked for: off'))
    # Stage 1c/1d's guard rail: an indirect call or jump whose target is a constant built in the same straight-line run
    # (lis + addi / ori -> mtctr -> bctr / bctrl: 2026-11-12 census, ~514 of the ~1,120 unresolved bctr) reaches its
    # target like a direct branch, so nothing says the target follows the convention: it counts as an unknown direct
    # call of that target (its UE bound by HOOK_USE as before, its LiveOut everything), never as a pointer call.
    n_const = 0
    for addr, (_, lines) in bodies.items():
        nodes = parsed[addr]
        if not any(node.indirect for node in nodes):
            continue
        comments = comments_of(lines)
        for i, node in enumerate(nodes):
            if not node.indirect or node.call or i >= len(comments):
                continue
            target = const_ctr(comments, i)
            if target is not None and target in parsed:
                node.call = (target, False)
                node.indirect = False
                # Port 1039 (clos2-nx f2409c32b): a hooked call, as said above. Without the mark it kept the parser's INDIRECT_USE for
                # good: idea 91's assumption lowers the reads of indirect and hook nodes only, so one such site that is reached by a
                # pointer made every indirect call of the game read cr0, cr1, cr5, cr7, f9-f13 and v3-v13. Its target is in `taken`
                # (its address is built by a lis pair; put there where that scan missed it), so what it reads on entry is part of the
                # check that ends the assumption.
                node.hook = lds.MORE_FORMS or node.hook
                if lds.MORE_FORMS and target not in taken:
                    taken[target].add('constant target')
                n_const += 1
    print('reg_liveness: %d indirect calls / jumps of a constant target counted as unknown direct calls' % n_const)

    # Calls through hooks that run the original's statements or a native that reads what the original reads: as
    # leaf_dead_stores.py counts them (its SASRT_HOT_HOOK_NATIVE natives and the localized copies' lists).
    # renut-ultimate (port 121): the base's hand-written natives, app/src/cpu/hot/hand.txt (the address first on each
    # line), as its leaf_dead_stores.py reads them.
    hand = os.path.join(ROOT, 'app', 'src', 'cpu', 'hot', 'hand.txt')
    natives = set(int(m.group(1), 16) for m in re.finditer(r'^([0-9A-Fa-f]{8})\b',
                                                             open(hand, encoding='utf-8').read(), re.M))
    listed = set()
    for path in lds.COPY_LISTS:
        try:
            for line in open(path, encoding='utf-8', errors='ignore'):
                m = re.match(r'\s*(?:sub_)?([0-9A-Fa-f]{8})\b', line)
                if m:
                    listed.add(int(m.group(1), 16))
        except OSError:
            pass
    # sasrt-nx (2026-11-12, stage 1c): only image pointers to a function (a data word: vtables, tables; a lis pair: an
    # address built in guest code) make its callers the convention's; a function an app source names (a hook, a hand
    # native), the entry point, or one a named (unparsed) function calls can be called by code that reads anything
    # after it. The exit bound and the copies rule below take only the first kind.
    # (Two lists name functions without calling them: app/indirect_promotions.txt, the generator's promoted indirect
    # calls, which the tree shows as REX_PROMOTED calls; app/src/hot/localized.txt, the copy list unused since
    # 2026-11-08, which leaf_dead_stores.py's scan still reads.)
    # renut-ultimate (port 121): the base's leaf_dead_stores.py reads neither list as naming a function (ports 74 and
    # 108: the copy lists and app/indirect_promotions.txt, the hand natives' drafts), so only the two image kinds.
    POINTER_REASONS = ('data word', 'lis pair')
    # renut-ultimate (2026-12-09, game-code idea 66; docs/game-code-ideas.md): a promoted target too. leaf_dead_stores.py
    # marks every target of a promoted indirect call taken ('promoted target': its parse saw only a multi-target
    # promotion's first target); this file counts the later targets as call sites ("further targets of multi-target
    # promoted calls"), and a promoted target is an indirect call's target, entered through a pointer like the two
    # image kinds: the same exit bound. Without it, the 407 promotions of app/indirect_promotions.txt (game-code idea
    # 62) made 219 of Beautiful Katamari's functions read as live in every register after their return, and 236 copies
    # wrote back volatile registers no caller reads. RENUT_LIVENESS_PROMOTED_POINTER=0: as before.
    if os.environ.get('RENUT_LIVENESS_PROMOTED_POINTER', '1') != '0':
        POINTER_REASONS += ('promoted target',)
    # renut-ultimate (2026-12-09, game-code idea 100; docs/game-code-ideas.md): and app/overrides.toml's mention. Its
    # [functions] table lists the code pointers tools/pointer_fixpoint.py found in data or built in code (vtables,
    # callbacks), whose functions the scan's own passes may miss: entered through a pointer, as the image kinds. A
    # toml has no host code that could call one and read more after it; a direct caller still adds its after-set.
    # Before, its 200 functions in Beautiful Katamari wrote back every volatile register at a return, and their callees
    # took that on through their tail positions. RENUT_LIVENESS_OVERRIDES_POINTER=0: as before.
    # (And app/renut_config.toml, the code generator's settings: its 17 mentions are comments and lists, no caller.)
    if os.environ.get('RENUT_LIVENESS_OVERRIDES_POINTER', '1') != '0':
        POINTER_REASONS += ('named in app/overrides.toml', 'named in app/renut_config.toml')
    # renut-ultimate (2026-12-09, game-code idea 103): a hand native's guest call. The natives
    # (app/src/cpu/hot/banjo_hand_natives.h) are written from their guest originals, which stay in this analysis as the
    # same calls' direct sites, and are checked against them (their verify keys, the PC guard): after the call a native
    # reads what its original reads there, which that site already adds. Its mention adds no other caller, so the
    # function takes the exit bound plus its direct sites, not everything (sub_82275268, called by the native of
    # sub_82277E70, made the hot dispatcher chain sub_822752F0 -> sub_822744E8 write r11 back at every return).
    # RENUT_LIVENESS_NATIVE_CALLS_MIRROR=0: as before.
    if os.environ.get('RENUT_LIVENESS_NATIVE_CALLS_MIRROR', '1') != '0':
        POINTER_REASONS += ('named in app/src/cpu/hot/banjo_hand_natives.h',)
    # Batch 9, idea 602 (2026-12-27): the image's entry point and what the XEX exports by ordinal. The first is called by the host's thread
    # start, which reads r3 when it returns (sdk/src/system/xthread.cpp), the second by other modules' guest code: both the convention's, as
    # a pointer's caller. Since port 1043 found this image's entry point, its LiveOut of everything ran down every call chain under it:
    # 3,286 of Beautiful Katamari's functions wrote back f7-f11, v5-v7, cr5, cr7 at their return for nobody (483 before).
    # RENUT_LIVENESS_ENTRY_EXIT=0: as before.
    if os.environ.get('RENUT_LIVENESS_ENTRY_EXIT', '1') != '0':
        POINTER_REASONS += ('entry point', 'XEX export')

    # renut-ultimate (2026-12-10, game-code idea 133; docs/game-code-ideas.md): a function the host sources name (a
    # hook's replaced original, a guest function host code calls) is entered from host code, which follows the
    # convention on return as a pointer's caller does: the exit bound, as for the pointers. And a call written
    # `sub_X(ctx, base)` of a hooked X (the hook may run X's original and return to this caller) adds its after-set
    # to X's LiveOut, with what X's hooks read (tools/import_reads.py's hook_reads), instead of making it everything:
    # the hooked D3D originals' LiveOut of everything had run down every call chain under them (10,704 functions
    # held r5-r10 live at their exit). A hook whose reads are not known keeps everything.
    # RENUT_LIVENESS_HOOK_EXIT=0: as before.
    HOOK_EXIT = os.environ.get('RENUT_LIVENESS_HOOK_EXIT', '1') != '0'

    # Batch 9, idea 5701 (2026-12-27): a later target of a promoted chain that a hook replaces takes the exit bound, its hooks' reads and this
    # site's after-set, as a first target does (idea 133), not everything. RENUT_LIVENESS_EXTRA_HOOKS=0: everything, as before.
    EXTRA_HOOKS = os.environ.get('RENUT_LIVENESS_EXTRA_HOOKS', '1') != '0'

    def pointer_only(addr):
        return all(r in POINTER_REASONS or (HOOK_EXIT and r.startswith('named in app/src/'))
                   for r in taken.get(addr, ()))

    def hook_exit(callee):
        """The hooks' reads of a hooked callee whose LiveOut takes the exit bound (None: everything)."""
        if not HOOK_EXIT:
            return None
        k = hook_known().get(callee)
        return None if k is None else k[0]

    # A call through the hook of a localized copy runs the copy (this tree's own statements, guard-checked) or the
    # original: it reads and writes what the original does. leaf_dead_stores.py counts it as known only for copies
    # not in `taken`; a copy reached through image pointers too is the same copy for its direct callers.
    copies = {addr for addr in listed if addr in starts and
              all(r in POINTER_REASONS for r in taken.get(addr, ()))}  # (strict: no hooked function, idea 133)
    # sasrt-nx (2026-11-12 18:40): a promoted call with several targets (`if (REX_PROMOTED_IS(..a..)) { sub_a(...) }
    # else if (REX_PROMOTED_IS(..b..)) { sub_b(...) } ...`) calls each of them: all are call sites. The parser keeps
    # only the first (node.call); the others go to node.extra. Without them a later target's LiveOut lacked this
    # caller's after-set (guard: r8 of sub_826A1D38 through its second target 823FE090).
    n_extra = 0
    for addr, (_, lines) in bodies.items():
        nodes = parsed[addr]
        if not any(node.indirect and node.call for node in nodes):
            continue
        idx = node_of_lines(lines)
        for line, k in zip(lines, idx):
            if k is None or k >= len(nodes) or 'REX_PROMOTED_IS' not in line:
                continue
            node = nodes[k]
            found = [(int(m.group(2), 16), bool(m.group(1))) for m in lds.CALL.finditer(line)]
            if node.call:
                found = [t for t in found if t[0] != node.call[0]]
            more = tuple(t for t in dict.fromkeys(found))
            if more:
                node.extra = tuple(node.extra) + more
                n_extra += len(more)
    print('reg_liveness: %d further targets of multi-target promoted calls counted as call sites' % n_extra)
    for nodes in parsed.values():
        for node in nodes:
            if node.call and not node.call[1] and (node.call[0] in natives or node.call[0] in copies):
                node.call = (node.call[0], True)
            if node.extra:
                node.extra = tuple((t, kn or t in natives or t in copies) for t, kn in node.extra)

    # 1. UE to a fixed point.
    hook_use = [HOOK_USE]  # (game-code idea 91: settled below)

    ue_hard = {}      # (game-code idea 271: the part of UE that instructions read themselves)
    change = may_change(parsed) if LEFTOVERS else {}
    left_of = {addr: [left_by(node, change) if LEFTOVERS else 0 for node in nodes] for addr, nodes in parsed.items()}
    leftovers = {addr: forward_leftovers(nodes, left_of[addr]) if LEFTOVERS else [0] * len(nodes) for addr, nodes in parsed.items()}

    def upward_exposed():
        summary = {}
        for addr, nodes in parsed.items():
            undefined = lds_forward(nodes)
            if LEFTOVERS:      # game-code idea 271: an unknown callee's argument is the caller's only where no call came between
                garbage = leftovers[addr]
                for node, g in zip(nodes, garbage):
                    if node.indirect or node.hook or node.given:
                        node.use &= ~(conventional(node) & g)
            else:
                garbage = [0] * len(nodes)
            local = hard = 0
            calls = []
            for node, state, g in zip(nodes, undefined, garbage):
                local |= node.use & state
                hard |= node.use & ~conventional(node) & state
                if node.call:
                    calls.append((node.call, state, state & ~(g & ARGUMENTS)))
                for t in node.extra:
                    calls.append((t, state, state & ~(g & ARGUMENTS)))
            summary[addr] = (local, calls, hard)
        ue = {addr: s[0] for addr, s in summary.items()}
        ue_hard.clear()
        ue_hard.update((addr, s[2]) for addr, s in summary.items())
        callers_of = collections.defaultdict(set)
        for addr, (_, calls, _) in summary.items():
            for (callee, known), _, _ in calls:
                callers_of[callee].add(addr)
                if not known:  # (game-code idea 107: a hook's guest originals' reads count at its calls)
                    for g in hook_known().get(callee, (0, ()))[1]:
                        callers_of[g].add(addr)
        work = set(summary)
        while work:
            addr = work.pop()
            local, calls, hard = summary[addr]
            new, hd = local, hard
            for (callee, known), state, given in calls:
                if known:      # (game-code idea 271: what the callee's own instructions read counts wherever it comes from)
                    h = ue_hard.get(callee, ALL)
                    hd |= h & state
                    new |= (h & state) | (ue.get(callee, ALL) & given)
                else:
                    m = hook_mask(callee, ue, hook_use[0])
                    hd |= (m & ~ARGUMENTS if LEFTOVERS else m) & state
                    new |= m & given | (m & ~ARGUMENTS & state)
            if new != ue[addr] or hd != ue_hard[addr]:
                ue[addr] = new
                ue_hard[addr] = hd
                work |= callers_of[addr]
        return ue

    # renut-ultimate (2026-12-09, game-code idea 91; docs/game-code-ideas.md): an indirect call reaches a function
    # through a pointer, which follows the convention: it reads none of the volatile CR fields (cr0, cr1, cr5-cr7) nor
    # CTR on entry (the target travels as the dispatch's argument, not through ctx.ctr). Checked, not assumed: under
    # the assumption every function whose address is taken (any reason) is analysed, and a field one of them reads on
    # entry anyway (an mfcr that saves the whole CR word, a value read before any compare) leaves the assumption, until
    # none does (the shortest chain of calls to such a read would end in a function that reads it itself). Those
    # left are not handed over at an indirect call when dead after it. RENUT_LIVENESS_INDIRECT_CR_CTR=0: all handed.
    # The same for a call the analysis cannot follow (an app or SDK hook, a kernel import: host code, which reads no
    # guest CR field or CTR) when HOOKS_ABI holds: the hooked functions' own guest bodies are checked with the
    # pointer-reached ones (a hook may run its original).
    assumed = CR_CTR_VOLATILE if os.environ.get('RENUT_LIVENESS_INDIRECT_CR_CTR', '1') != '0' else 0
    # renut-ultimate (2026-12-10, game-code idea 126; docs/game-code-ideas.md): the same check for every volatile
    # register (r0, r3-r12, f0-f13, v0-v13, v32-v63): an indirect call (and a hook's or an import's call the analysis
    # cannot follow) reads only those some function a pointer can reach reads on entry; the rest leave the assumption
    # round by round as above. Each such call read every one of them: the polymorphic calls in the busiest copies
    # handed over v0-v13 and f1-f13 at every call, and every function whose tree made an indirect call read them on
    # entry, so the direct calls of those and the members holding them did too (the b5count run's busiest hand-over
    # lines). RENUT_LIVENESS_INDIRECT_VOLATILE=0: only the CR fields, CTR and XER, as before.
    if assumed and os.environ.get('RENUT_LIVENESS_INDIRECT_VOLATILE', '1') != '0':
        assumed |= INDIRECT_VOLATILE
    unknown = set()
    for nodes in parsed.values():
        for node in nodes:
            for callee, known in ((node.call,) if node.call else ()) + tuple(node.extra):
                if not known and callee in parsed:
                    unknown.add(callee)
    reached = set()
    for nodes in parsed.values():
        for node in nodes:
            if node.call:
                reached.add(node.call[0])
            for t, _ in node.extra:
                reached.add(t)
    no_entry = {a for a in parsed if a not in reached and a not in taken} if NO_ENTRY_POINTER else set()  # idea 102
    check = set(taken) | unknown | no_entry
    assumed, ue, rounds = settle_indirect_assumption(parsed, check, upward_exposed, assumed, hook_use)
    print('reg_liveness: an indirect call\'s or a hook\'s target reads none of %s on entry (%d rounds; game-code '
          'idea 91)' % (', '.join(reg_names(assumed)) or '(nothing held)', rounds))

    def callee_use(callee, known, g=0):
        """(what instructions read, what is handed on as arguments) at a call; g: what some call left garbage in on every way here"""
        if not LEFTOVERS:
            return (ue.get(callee, ALL) if known else hook_mask(callee, ue, hook_use[0])), 0
        if known:
            h = ue_hard.get(callee, ALL)
            return h, ue.get(callee, ALL) & ~h & ~(g & ARGUMENTS)
        m = hook_mask(callee, ue, hook_use[0])
        return m & ~ARGUMENTS, m & ARGUMENTS & ~g

    def uses_of(node, g=0):
        c = conventional(node) if LEFTOVERS else 0
        hard, conv = node.use & ~c, c
        for callee, known in ((node.call,) if node.call else ()) + tuple(node.extra):
            h, v = callee_use(callee, known, g)
            hard |= h
            conv |= v
        return hard, conv

    def use_of(node):
        return uses_of(node)[0] | uses_of(node)[1]

    # renut-ultimate (2026-12-10, diagnostics): RENUT_LIVENESS_UE_WHY=<address>:<register>[,...] prints why a register is
    # read on entry to a function (its upward-exposed set): the first node reading it before any write, down the calls.
    for item in filter(None, os.environ.get('RENUT_LIVENESS_UE_WHY', '').split(',')):
        a_txt, r_txt = item.split(':')
        bit = [m for m in range(NBITS) if reg_names(1 << m) == [r_txt]]
        addr, depth = int(a_txt, 16), 0
        while bit and depth < 16 and addr in parsed:
            depth += 1
            b = 1 << bit[0]
            nodes = parsed[addr]
            print('ue-why %08X: %s on entry: %s' % (addr, r_txt, bool(ue.get(addr, ALL) & b)))
            nxt = None
            for i, (node, state) in enumerate(zip(nodes, lds_forward(nodes))):
                if not state & b:
                    continue
                if node.use & b:
                    print('  node %d reads it itself%s' % (i, ' (indirect call)' if node.indirect else ''))
                    break
                for callee, known in ((node.call,) if node.call else ()) + tuple(node.extra):
                    if (ue.get(callee, ALL) if known else hook_mask(callee, ue, hook_use[0])) & b:
                        print('  node %d calls %08X (%s) which reads it' % (i, callee, 'known' if known else 'hook'))
                        nxt = callee if known else None
                        break
                if nxt is not None or (node.call and not node.call[1]):
                    break
            if nxt is None:
                break
            addr = nxt

    # 2. Per call site: (A, T) as leaf_dead_stores.py (live after = A | LiveOut(caller) & T).
    site_at = {}                                   # caller -> [(node index, callee, known, A, T)]
    sites = collections.defaultdict(list)
    tails = collections.defaultdict(set)
    direct = collections.Counter()
    ind_at = {}                                    # caller -> [(node index, A, T)] of its indirect calls (stage 1d)
    # renut-ultimate (2026-12-14, game-code idea 252; docs/game-code-ideas.md): the same of a promoted call's second and third
    # targets. Their calls had no row, so a copy handed over every register it might have changed there.
    extra_at = collections.defaultdict(list)
    for addr, nodes in parsed.items():
        if not any(node.call or node.indirect for node in nodes):
            continue
        left = left_of[addr]
        both = [uses_of(node, g) for node, g in zip(nodes, leftovers[addr])]
        at_ = {id(node): k for k, node in enumerate(nodes)}
        live_a = lds_backward(nodes, lambda node: both[at_[id(node)]][0], 0)
        live_t = lds_backward(nodes, lambda node: 0, ALL)
        # game-code idea 271: the arguments of later calls, and what the caller's caller hands on, up to a call that may change them
        live_c = backward_conventional(nodes, [b[1] for b in both], left, 0) if LEFTOVERS else [0] * len(nodes)
        live_u = backward_conventional(nodes, [0] * len(nodes), left, ALL) if LEFTOVERS else live_t
        here = []
        ind = []
        for i, node in enumerate(nodes):
            if node.indirect:
                ind_a = 0
                ind_t = ALL if node.exit else 0
                ind_u = ind_t
                for s in node.succ:
                    ind_a |= live_a[s] | (live_c[s] & ~left[i])
                    ind_t |= live_t[s]
                    ind_u |= live_u[s]
                ind.append((i, ind_a, ind_t, ind_u & ~left[i]))
            if not node.call:
                continue
            callee, known = node.call
            direct[callee] += 1
            # (leaf_dead_stores.py's rule: a tail call passes the caller's LiveOut on through `tails`, not as T)
            out_a = 0
            out_t = ALL if (node.exit and not node.tail) else 0
            out_c = 0
            out_u = out_t
            for s in node.succ:
                out_a |= live_a[s]
                out_t |= live_t[s]
                out_c |= live_c[s] & ~left[i]
                out_u |= live_u[s]
            out_u &= ~left[i]
            # For this site's own hand-over: after a tail call the caller returns, so its LiveOut is live after it.
            here.append((i, callee, known, out_a | out_c, ALL if node.tail else out_t, ALL & ~left[i] if node.tail else out_u))
            extra_at[addr] += [(i, t, kn, out_a | out_c, ALL if node.tail else out_t, ALL & ~left[i] if node.tail else out_u)
                               for t, kn in node.extra]
            if not known and hook_exit(callee) is None:  # (game-code idea 133: a hooked callee's site counts)
                continue
            if node.tail:
                tails[callee].add(addr)
            if not node.tail or node.succ:
                sites[callee].append((addr, out_a, out_t, out_c, out_u))
            for t, kn in node.extra:
                direct[t] += 1
                if not kn and (not EXTRA_HOOKS or hook_exit(t) is None):  # (idea 5701)
                    continue
                if node.tail:
                    tails[t].add(addr)
                if not node.tail or node.succ:
                    sites[t].append((addr, out_a, out_t, out_c, out_u))
        site_at[addr] = here
        if ind:
            ind_at[addr] = ind

    # 3. LiveOut to a fixed point.
    # renut-ultimate (2026-12-10, game-code idea 129; docs/game-code-ideas.md): the exit bound's margin checked instead
    # of assumed. EXIT_DEAD kept r4, f2-f4 and v2-v4 live at the exit of a function entered through a pointer, as
    # possible results "with a margin"; r3, f1 and v1 stay (a host callback reads them too). The margin is taken as
    # dead, LiveOut solved, and any margin register some indirect call site (or promoted fallback) reads after its call
    # before writing it leaves the assumption, until none does: a caller that reads one after a call through a
    # pointer makes it live after that site, which this sees. RENUT_LIVENESS_EXIT_MARGIN=0: the margin kept, as before.
    live_args = {}      # (game-code idea 271: what is live at a function's exit only as an argument somebody hands on)

    def solve_live_out(exit_dead):
        live_out = {}
        for addr, nodes in parsed.items():
            if addr in taken:
                live_out[addr] = ALL & ~exit_dead if pointer_only(addr) else ALL
            elif not direct[addr]:
                thunk = len(nodes) == 4 and nodes[3].tail
                # renut-ultimate (2026-12-09, game-code idea 102; docs/game-code-ideas.md): a function no direct call reaches
                # and whose address nothing names is entered, if at all, through a pointer the scans do not see (an
                # exception table's handler, an address computed another way): the convention's exit bound, as for the
                # pointers the scans see, not everything (which its tail-called callees took on). It is checked with them
                # for idea 91's entry reads too. RENUT_LIVENESS_NO_ENTRY_POINTER=0: everything, as before.
                live_out[addr] = 0 if thunk else (ALL & ~exit_dead if NO_ENTRY_POINTER else ALL)
            else:
                live_out[addr] = 0
        for nodes in parsed.values():
            for node in nodes:
                if node.call and not node.call[1] and node.call[0] in live_out:
                    hm = hook_exit(node.call[0])  # (game-code idea 133)
                    live_out[node.call[0]] = ALL if hm is None else (
                        live_out[node.call[0]] | (ALL & ~exit_dead) | hm)
                for t, kn in node.extra:
                    if not kn and t in live_out:
                        hm = hook_exit(t) if EXTRA_HOOKS else None  # (idea 5701: as the first target of the call)
                        live_out[t] = ALL if hm is None else (live_out[t] | (ALL & ~exit_dead) | hm)
        live_args.clear()
        live_args.update((addr, 0) for addr in parsed)
        callees_of = collections.defaultdict(set)
        for callee, lst in sites.items():
            for caller, *_ in lst:
                callees_of[caller].add(callee)
        for callee, callers in tails.items():
            for caller in callers:
                callees_of[caller].add(callee)
        work = set(addr for addr in parsed if live_out[addr] != ALL)
        while work:
            addr = work.pop()
            if live_out[addr] == ALL:
                continue
            new, args = live_out[addr], live_args[addr]
            for caller, out_a, out_t, out_c, out_u in sites.get(addr, ()):
                new |= out_a | (live_out.get(caller, ALL) & out_t)
                args |= out_c | (live_args.get(caller, 0) & out_u)
            for caller in tails.get(addr, ()):
                new |= live_out.get(caller, ALL)
                args |= live_args.get(caller, 0)
            if new != live_out[addr] or args != live_args[addr]:
                live_out[addr] = new
                live_args[addr] = args
                work |= callees_of[addr]
        return live_out, callees_of

    exit_dead = EXIT_DEAD | (EXIT_MARGIN if os.environ.get('RENUT_LIVENESS_EXIT_MARGIN', '1') != '0' else 0)
    margin_rounds = 0
    while True:
        margin_rounds += 1
        live_out, callees_of = solve_live_out(exit_dead)
        read_after = 0
        margin_why = {}  # (RENUT_LIVENESS_MARGIN_WHY=1: the first site reading each margin register after its call)
        for addr_, ind_ in ind_at.items():
            for i_, out_a_, out_t_, out_u_ in ind_:
                after_ = out_a_ | (live_out.get(addr_, ALL) & out_t_) | (live_args.get(addr_, 0) & out_u_)
                read_after |= after_
                for b_ in range(NBITS):
                    if EXIT_MARGIN >> b_ & 1 and after_ >> b_ & 1 and b_ not in margin_why:
                        margin_why[b_] = (addr_, i_, 'read after the call' if out_a_ >> b_ & 1 else
                                          'through the LiveOut (%s)' % ('everything' if live_out.get(addr_, ALL) == ALL
                                                                        else 'its callers'))
        if os.environ.get('RENUT_LIVENESS_MARGIN_WHY'):
            for b_, (a_, i_, how) in sorted(margin_why.items()):
                print('reg_liveness (idea 129): %s after the indirect call at %08X node %d: %s; taken %s, direct %d' % (
                    reg_names(1 << b_)[0], a_, i_, how, sorted(taken.get(a_, ())), direct[a_]))
        bad = exit_dead & EXIT_MARGIN & read_after
        if not bad:
            break
        exit_dead &= ~bad
    print('reg_liveness: at the exit of a function entered through a pointer, of the margin %s are dead (%d rounds; '
          'game-code idea 129)' % (', '.join(reg_names(exit_dead & EXIT_MARGIN)) or 'none', margin_rounds))

    # renut-ultimate (2026-12-09): RENUT_LIVENESS_WHY=<address>[,<address>...] prints where a function's LiveOut comes
    # from (its taken reasons, its call sites' contributions, its tail callers), naming the registers given in
    # RENUT_LIVENESS_WHY_REGS (default: the CR fields and CTR).
    for why in filter(None, os.environ.get('RENUT_LIVENESS_WHY', '').split(',')):
        w = int(why, 16)
        regs_of = lambda m: ','.join(n for n in reg_names(m) if n in os.environ.get(
            'RENUT_LIVENESS_WHY_REGS', 'cr0,cr1,cr2,cr3,cr4,cr5,cr6,cr7,ctr,xer').split(','))
        print('why %08X: LiveOut %s; taken %s; direct %d' % (w, regs_of(live_out.get(w, ALL)),
                                                            sorted(taken.get(w, ())), direct[w]))
        for caller, out_a, out_t, *_ in sites.get(w, ()):
            print('  site in %08X: after %s, through its LiveOut %s (%s)' % (
                caller, regs_of(out_a), regs_of(out_t & live_out.get(caller, ALL)), regs_of(live_out.get(caller, ALL))))
        for caller in tails.get(w, ()):
            print('  tail from %08X: %s' % (caller, regs_of(live_out.get(caller, ALL))))
        for k, node in enumerate(parsed.get(w, ())):
            u = use_of(node) & (CR_ALL | CTR | XER)
            if u:
                print('  node %d reads %s%s%s' % (k, regs_of(u), ' (call %08X, known %s)' % node.call if node.call else '',
                                                  ' indirect' if node.indirect else ''))

    # 4. Per call site, what need not be handed over: not in the callee's UE, not live after the call.
    out_sites = {}
    skipped = collections.Counter()
    n_sites = 0
    for addr, here in site_at.items():
        rows = []
        for i, callee, known, out_a, out_t, out_u in here:
            n_sites += 1
            if not known and not HOOKS_ABI:
                continue
            after = out_a | (live_out.get(addr, ALL) & out_t) | (live_args.get(addr, 0) & out_u)
            skip = ALL & ~(sum(callee_use(callee, known, leftovers[addr][i])) | after)
            # game-code idea 119 (2026-12-10): every site's row, with what is live after it (its fourth field), for a
            # member copy's write-backs narrowed to its call sites in one closure (tools/localize_native.py)
            if skip or SITE_AFTER:
                rows.append([i, '%08X' % callee, '%x' % skip, '%x' % after])
                for b in range(NBITS):
                    if skip >> b & 1:
                        skipped['r' if b < 32 else 'f' if b < 64 else 'v' if b < 192 else 'c'] += 1
        if rows:
            out_sites['%08X' % addr] = rows
    # sasrt-nx (2026-11-12, stage 1d): an indirect call (and the fallback of a promoted one) reaches a function through
    # a pointer, which reads no scratch vector register on entry (INDIRECT_USE): those dead after the call need not be
    # handed over.
    out_extra = {}  # game-code idea 252
    for addr, here in extra_at.items():
        rows = []
        for i, callee, known, out_a, out_t, out_u in here:
            if known or HOOKS_ABI:
                after = out_a | (live_out.get(addr, ALL) & out_t) | (live_args.get(addr, 0) & out_u)
                skip = ALL & ~(sum(callee_use(callee, known, leftovers[addr][i])) | after)
                if skip:
                    rows.append([i, '%08X' % callee, '%x' % skip, '%x' % after])
        if rows:
            out_extra['%08X' % addr] = rows
    print('reg_liveness: %d further targets of promoted calls with registers that need not be handed over (game-code idea 252)' %
          sum(len(v) for v in out_extra.values()))
    out_ind = {}
    n_ind = 0
    for addr, ind in ind_at.items():
        rows = []
        for i, out_a, out_t, out_u in ind:
            n_ind += 1
            skip = (INDIRECT_SCRATCH_V | assumed | (leftovers[addr][i] & ARGUMENTS)) & ~(  # (+ ideas 91 and 271)
                out_a | (live_out.get(addr, ALL) & out_t) | (live_args.get(addr, 0) & out_u))
            if skip:
                rows.append([i, '%x' % skip])
                skipped['iv'] += bin(skip).count('1')
        if rows:
            out_ind['%08X' % addr] = rows
    print('reg_liveness: %d functions, %d direct call sites, %d with registers that need not be handed over '
          '(general %d, float %d, vector %d, CR / CTR %d register-sites); %d functions with an address outside direct '
          'calls' % (
              len(parsed), n_sites, sum(len(v) for v in out_sites.values()), skipped['r'], skipped['f'],
              skipped['v'], skipped['c'], len(taken)))
    print('reg_liveness: %d indirect call sites, %d with scratch vector registers that need not be handed over (%d '
          'register-sites); exit bound %s' % (n_ind, sum(len(v) for v in out_ind.values()), skipped['iv'],
                                             'on' if EXIT_ABI else 'off'))
    xer_ok, xer_why = xer_so_constant(bodies) if XER_LIVE else (False, 'RENUT_LIVENESS_XER=0')  # game-code idea 124
    print('reg_liveness: XER (its carry bit) in the masks: %s' % ('yes, its summary-overflow bit is never set'
                                                                if xer_ok else 'no (%s)' % xer_why))
    if a.check:
        return
    originals = {k: v[1] for k, v in sorted(hook_known().items())}
    takes = taken_arguments([g for v in originals.values() for g in v], parsed, leftovers)
    with open(OUT_JSON + '.tmp', 'w') as f:
        # renut-ultimate (2026-12-09, game-code idea 68; docs/game-code-ideas.md): the functions entered through a
        # pointer only (no direct call, no tail call reaches them): every caller is an indirect call site, which
        # follows the convention, under which ctr, xer and the CR fields cr0, cr1 and cr5-cr7 are volatile like r0 and
        # r5-r12 (EXIT_DEAD). This file's masks do not hold them; tools/localize_native.py leaves them out of these
        # functions' returns. A function a direct caller also reaches is not listed (that caller's reads are not known).
        exit_abi = sorted('%08X' % k for k in parsed if EXIT_ABI and (pointer_only(k) if k in taken else NO_ENTRY_POINTER)
                          and not direct[k] and not tails.get(k))  # (no entry at all: game-code idea 102)
        json.dump({'gen': os.path.abspath(a.gen), 'stamp': tree_stamp(a.gen),
                   'live_out': {'%08X' % k: '%x' % (v | live_args.get(k, 0)) for k, v in sorted(live_out.items())},
                   'sites': out_sites, 'extra': out_extra, 'indirect': out_ind, 'exit_abi': exit_abi,
                   # Batch 9, idea 602 (2026-12-27), for tools/codegen_batch9.py: what each function may read of its caller's registers
                   # (a hooked one: what its hooks read too; one that is not here: everything), the registers no function reached
                   # through a pointer reads on entry, and the generator's run this table belongs to.
                   'entry': {'%08X' % k: '%x' % (v | (hook_mask(k, ue, hook_use[0]) if k in unknown else 0)) for k, v in sorted(ue.items())},
                   'pointer_unread': '%x' % (assumed | INDIRECT_SCRATCH_V), 'tree': tree_id(a.gen),
                   # 2026-12-27, for tools/localize_native.py: the arguments the guest originals of a hooked function take.
                   'originals': {'%08X' % k: '%x' % functools.reduce(int.__or__, (takes.get(g, ARGUMENTS) for g in v), 0)
                                 for k, v in originals.items()},
                   'cr_ctr': CR_CTR,  # game-code idea 89: the masks hold the CR fields and CTR (bits 192-200)
                   'xer': bool(xer_ok)}, f)  # game-code idea 124: and XER's carry bit (bit 201)
        print('reg_liveness: %d functions entered through a pointer only: ctr, xer, cr0, cr1, cr5-cr7 dead at their '
              'exit (game-code idea 68)' % len(exit_abi))
    os.replace(OUT_JSON + '.tmp', OUT_JSON)


# renut-ultimate (2026-12-14, game-code idea 271; docs/game-code-ideas.md): an argument is a value somebody put there. A call through a pointer
# (or of a hook, an import) counted as reading every argument register some function a pointer can reach reads, also those that hold
# what the call before it left in them: the copies loaded r4 to r10 back after a call and stored them again before the next, garbage both
# times (a seventh of Beautiful Katamari's main thread's busiest loop). The 360's convention: a volatile register a call may have changed is
# undefined after it, but for the results (r3, f1, v1). So such a read (a conventional one) reaches back to the last call that may have
# changed the register and no further, and a register that holds such a leftover on every way to the call is no argument of it. The reads of
# instructions (and of a known callee's own instructions before it writes the register) stay as they are, wherever the value comes from:
# the hand-written parts of the C runtime do hand values back in other registers. tools/cc_exit_census.py looks at a game's code for
# reads after calls. RENUT_LIVENESS_LEFTOVERS=0: as before.
LEFTOVERS = os.environ.get('RENUT_LIVENESS_LEFTOVERS', '1') != '0'
LEFT_BY_CALL = INDIRECT_VOLATILE & ~(R(3) | F(1) | V(1))      # what a call may leave garbage in
ARGUMENTS = INDIRECT_VOLATILE


def may_change(parsed):
    """{function: the volatile registers but the results that it or anything it calls may write}"""
    own, callees, callers = {}, {}, collections.defaultdict(set)
    for addr, nodes in parsed.items():
        m, c = 0, set()
        for node in nodes:
            m |= node.defn
            if node.indirect or node.hook:
                m = ALL
            for t, known in ((node.call,) if node.call else ()) + tuple(node.extra):
                if known and t in parsed:
                    c.add(t)
                    callers[t].add(addr)
                else:
                    m = ALL
        own[addr], callees[addr] = m & LEFT_BY_CALL, c
    work = set(parsed)
    while work:
        a = work.pop()
        m = own[a]
        for c in callees[a]:
            m |= own[c]
        if m != own[a]:
            own[a] = m
            work |= callers[a]
    return own


def left_by(node, change):
    """what the call this node makes may leave garbage in (0: no call)"""
    if node.indirect or node.hook:
        return LEFT_BY_CALL
    m = 0
    for t, known in ((node.call,) if node.call else ()) + tuple(node.extra):
        m |= change.get(t, LEFT_BY_CALL) if known else LEFT_BY_CALL
    return m


def conventional(node):
    """the part of a node's reads that is its unknown callee's arguments"""
    if node.given:  # (idea 5703)
        return node.given & node.use & ARGUMENTS
    return node.use & ~node.own & ARGUMENTS if (node.indirect or node.hook) and node.own is not None else 0


def forward_leftovers(nodes, left):
    """per node, the registers that hold what some call left on every way to it"""
    n = len(nodes)
    state = [None] * n      # None: not reached yet
    if not n:
        return []
    state[0] = 0
    work = [0]
    while work:
        i = work.pop()
        out = (state[i] & ~nodes[i].defn & ~(R(3) | F(1) | V(1))) | left[i] if left[i] else state[i] & ~nodes[i].defn
        for s in nodes[i].succ:
            new = out if state[s] is None else state[s] & out
            if new != state[s]:
                state[s] = new
                work.append(s)
    return [x or 0 for x in state]


def backward_conventional(nodes, uses, left, boundary):
    """lds.backward for the conventional reads: they end at a call that may have changed the register"""
    n = len(nodes)
    live = [0] * n
    preds = [[] for _ in range(n)]
    for i, node in enumerate(nodes):
        for s in node.succ:
            preds[s].append(i)
    work = list(range(n))
    queued = [True] * n
    while work:
        i = work.pop()
        queued[i] = False
        out = boundary if nodes[i].exit else 0
        for s in nodes[i].succ:
            out |= live[s]
        new = uses[i] | (out & ~nodes[i].defn & ~left[i])
        if new != live[i]:
            live[i] = new
            for p in preds[i]:
                if not queued[p]:
                    queued[p] = True
                    work.append(p)
    return live


def why_read(parsed, ue, b, start, hook_use=None):
    """The shortest chain of calls from `start` to an instruction (or an unknown call) that reads register bit b before any write.
    Port 1039 (clos2-nx f2409c32b): the first callee that holds the bit, as before, could end in a loop of calls. Only printed."""
    parent, queue = {start: None}, collections.deque([start])
    while queue:
        a = queue.popleft()
        for k, (node, state) in enumerate(zip(parsed[a], lds_forward(parsed[a]))):
            if not state >> b & 1:
                continue
            end = None
            if node.use >> b & 1:
                end = 'node %d%s' % (k, ' (indirect/hook)' if node.indirect or node.hook else '')
            for callee, known in ((node.call,) if node.call else ()) + tuple(node.extra):
                if known and callee in parsed:
                    if ue.get(callee, 0) >> b & 1 and callee not in parent:
                        parent[callee] = a
                        queue.append(callee)
                elif end is None and (ALL if known or hook_use is None else hook_mask(callee, ue, hook_use[0])) >> b & 1:
                    end = 'node %d calls %08X (%s)' % (k, callee, 'not parsed' if known else 'hook')
            if end is not None:
                chain = [end]
                while a is not None:
                    chain.append('%08X' % a)
                    a = parent[a]
                return chain[::-1]
    return ['%08X' % start, 'no instruction found']


def settle_indirect_assumption(parsed, taken, upward_exposed, assumed, hook_use=None):
    """Game-code idea 91: the registers (of `assumed`) no function whose address is taken reads on entry, with indirect
    calls assumed not to read them. Returns (what holds, the UE under it, the rounds it took)."""
    rounds = 0
    while True:
        for nodes in parsed.values():
            for node in nodes:
                if node.indirect and node.own is not None:
                    node.use = node.own | (INDIRECT_USE & ~assumed)
                elif node.hook and node.own is not None and HOOKS_ABI:
                    node.use = node.own | ((HOOK_USE if node.hook is True else node.hook) & ~assumed)
        if hook_use is not None and HOOKS_ABI:
            hook_use[0] = HOOK_USE & ~assumed
        ue = upward_exposed()
        rounds += 1
        entry = 0
        readers = {}
        for addr in sorted(taken):
            if addr not in ue:
                continue  # not a parsed function (the entry point, which the host calls)
            e = ue[addr] & assumed
            entry |= e
            for b in range(NBITS):
                if e >> b & 1 and b not in readers:
                    readers[b] = addr
        if not entry:
            return assumed, ue, rounds
        if os.environ.get('RENUT_LIVENESS_WHY'):
            print('reg_liveness (idea 91) round %d: read on entry: %s' % (rounds, ', '.join(
                '%s by %08X' % (reg_names(1 << b)[0], a) for b, a in sorted(readers.items()))))
            for b, a in sorted(readers.items()):  # the chain down to the instruction that reads it
                print('  %s: %s' % (reg_names(1 << b)[0], ' -> '.join(why_read(parsed, ue, b, a, hook_use))))
        assumed &= ~entry


def lds_forward(nodes):
    """leaf_dead_stores.forward_undefined with this file's ALL."""
    n = len(nodes)
    state = [0] * n
    if not n:
        return state
    state[0] = ALL
    work = [0]
    queued = [False] * n
    queued[0] = True
    while work:
        i = work.pop()
        queued[i] = False
        out = state[i] & ~nodes[i].defn
        for s in nodes[i].succ:
            new = state[s] | out
            if new != state[s]:
                state[s] = new
                if not queued[s]:
                    queued[s] = True
                    work.append(s)
    return state


lds_backward = lds.backward  # (no ALL inside: the boundary and the uses come from the caller)

if __name__ == '__main__':
    main()
