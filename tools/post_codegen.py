#!/usr/bin/env python3
"""banjo-nx: the post-codegen steps of the optimised codegen (from sa2-nx's tools/post_codegen.py; docs/enhancements.md,
"Build-time"). Run after EVERY codegen: app/CMakeLists.txt appends this script to the generated renut_codegen command,
because the PC build re-runs the generator by itself whenever an input changes (renut_config.toml, the xex, the
generator) and that would otherwise drop the steps silently. Banjo ships only the optimised codegen (one NRO).

The sequence is sa2-nx's (its three CPU rounds of 2026-10-12, docs/enhancements.md "sa2-nx's CPU rounds"), on Banjo's one
flat tree (app/generated), with its localized native copies as the last step (2026-10-13):

  - tools/pch_no_volatile.py + tools/loop_barriers.py (required together: without barriers GCC turns guest polling
    loops into infinite loops) + tools/second_reads.py (port 1037: a word read twice in a row stays read twice);
  - tools/indirect_calls.py: every `bctrl` tagged with its site (PC census) and the sites of
    app/indirect_promotions.txt as guarded direct calls. Before loop_barriers.py (a loop needs no barrier when every
    way round it passes an indirect call, and a promoted call is no longer one) and before direct_calls.py;
  - tools/pch_cold_traps.py: the pch's trap helper out of line and cold;
  - tools/direct_calls.py --redo (calls between unhooked functions become direct, so GCC can inline them);
  - sasrt-nx's steps: tools/guest_cas.py (compare-and-swap without the legacy builtin's trailing `dmb ish` on
    AArch64), tools/flush_mode_flow.py (flush-mode checks the control flow and the callees fix: nothing on the Switch,
    still tested in the PC build; after direct_calls.py, whose --redo can turn a direct call back into a hooked one),
    tools/vec_byteswap.py (guest vector byte reversal without a table lookup on AArch64), tools/pch_neon_shuffles.py;
  - tools/ro_constants.py (loads from the image's read-only data as constants, the XEX's import records excepted
    with --xex; before float_loads.py),
    tools/float_loads.py (a single-precision load straight into a float register), tools/frame_traffic.py (only marks
    prologue statements: its elisions are opt-in and OFF, sa2-nx found them not exact);
  - tools/loop_locals.py (the ctx registers of a call-free loop as locals for the length of the loop), then
    tools/leaf_locals.py (the ctx registers of leaf functions with loops; it renames registers);
  - from sasrt-nx's round of 2026-10-14: tools/fp_sign_ops.py, tools/leaf_dead_stores.py, tools/single_floats.py,
    tools/vperm_one_source.py (a vperm of one vector as a one-register lookup;
    simde_mm_perm1_epi8_ in sdk/include/rex/ppc/intrinsics.h, sdk/tests/vmx_helpers_neon_test.cpp),
    tools/inline_memcalls.py (memcpy / memset of a constant size up to 64 bytes inline; sdk/include/rex/ppc/memcalls.h,
    sdk/tests/memcalls_test.cpp), tools/vec_unaligned_stores.py (stvlx / stvrx as a few stores instead of byte
    loops; sdk/include/rex/ppc/vec_unaligned.h, sdk/tests/vec_unaligned_test.cpp);
  - tools/ro_constants_cfg.py (2026-10-16): the read-only constants over the control-flow graph (after a label);
  - tools/localize_native.py --list: the localized native copies of the hot functions of
    app/src/cpu/hot/localized.txt, into app/generated/hot (app/src/cpu/banjo_hot_guest.cpp includes them);
  - tools/store_cards.py (2026-10-19): every guest store outside the stack also marks its 4 KB page's store card, last
    of all (Renut proves its cached vertex and index copies by the cards; REX_STORE_CARDS_OFF compiles them out);
  - app/generated/codegen_flavor.txt (the build's name in the "[enhancements]" log line).

ro_constants.py and the entry modes of flush_mode_flow.py need the generator's image dump, out/renut_image.bin: the
generator writes it when REXGLUE_DUMP_IMAGE names it (tools/pc_env.bat sets that for every PC build).

Every step takes its own work back out first, so the sequence can run again on a tree these same steps made: the second run
gives the same statements, in a slightly more cautious form in a few dozen files (exact; for a release, one run on fresh
code). Over a tree that OTHER versions of the steps made it warns, at its start and at its end (port 762,
tools/codegen_stamp.py): generate the code again first. RENUT_POST_CODEGEN_STRICT=1 stops there.

  python tools/post_codegen.py [--gen <generated folder>]
"""
import glob
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import codegen_stamp  # noqa: E402  (port 762)
import prefetch_ahead  # noqa: E402  (port 1856)
import card_pages  # noqa: E402  (port 2092: card_reach.h)


def gen_file(gen, suffix):
    """renut-ultimate (2026-11-19, port 186; found by sasrt-nx's sync): the generator names its files after the project
    (<project>_pch.h, <project>_init.cpp, <project>_recomp.N.cpp): renut_ in the base, a port's own name otherwise."""
    for name in sorted(os.listdir(gen)):
        m = re.fullmatch(r'(\w+)_recomp\.\d+\.cpp', name)
        if m:
            return os.path.join(gen, m.group(1) + '_' + suffix)
    return os.path.join(gen, 'renut_' + suffix)


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = os.path.join(ROOT, 'app')
GEN = os.path.join(APP, 'generated')
IMAGE = os.path.join(ROOT, 'out', 'renut_image.bin')
PROMOTIONS = os.path.join(APP, 'indirect_promotions.txt')
# Where a function's address can be written down outside the generated code (a hook, a host call of the original, a
# named function): the app's and the SDK's sources, and the tomls. NOT config/renut_funcs.toml: it lists every
# function boundary of the game, which would make every function look hooked.
HOOK_TOMLS = [APP, os.path.join(APP, 'config', 'renut_hooks.toml'), os.path.join(APP, 'config', 'renut_gpu_funcs.toml'),
              os.path.join(APP, 'config', 'renut_crt.toml')]


def module_folders(gen, scratch):
    """dmc_devil-nx (DMC-12, its docs/dmc_devil-notes.md: "tools/post_codegen.py omitted app/generated/ntjobcode/ (NTJobCode.xex,
    515 functions running MorphTargetBlending / CPUSkinningJob), leaving all 4,320 non-stack guest stores without store
    cards while Switch banjo_renut_store_cards = true skipped re-uploading mutated morph VBs"): the folders of a game's
    other modules (a manifest's [[modules]], the codegen's dll_targets.cmake). Each has its own <project>_recomp.N.cpp
    files and one <project>_pch.h, so store_cards.py runs on it as on the main tree. Found as gen's subfolders (the
    codegen's usual "generated/<module>") and, on the real tree, as the manifest's out_directory_path of each [[modules]]
    entry. DMC_MODULE_CARDS=0 in the environment: none (as before). Nothing found: nothing changes."""
    if os.environ.get('DMC_MODULE_CARDS', '1') == '0':
        return []
    candidates = [os.path.join(gen, name) for name in sorted(os.listdir(gen)) if name != 'hot']
    if not scratch:
        try:
            text = open(os.path.join(APP, 'renut_manifest.toml'), encoding='utf-8').read()
        except OSError:
            text = ''
        for block in re.split(r'(?m)^\s*\[\[modules\]\]\s*$', text)[1:]:
            block = re.split(r'(?m)^\s*\[', block, maxsplit=1)[0]
            m = re.search(r'(?m)^\s*out_directory_path\s*=\s*"([^"]+)"', block)
            if m:
                candidates.append(os.path.join(APP, m.group(1)))
    found = []
    for folder in candidates:
        folder = os.path.normpath(os.path.abspath(folder))
        if folder in found or not os.path.isdir(folder) or folder == os.path.normpath(os.path.abspath(gen)):
            continue
        if glob.glob(os.path.join(folder, '*_recomp.*.cpp')) and len(glob.glob(os.path.join(folder, '*_pch.h'))) == 1:
            found.append(folder)
    return found


LR_WRITE_SAME_ALL = os.environ.get('RENUT_LR_WRITE_SAME_ALL', '1') != '0'  # game-code idea 93


# 2026-12-16 (the codegen predictor's speed): the steps numbered in order, and three switches for runs that start from a saved
# tree. RENUT_POST_FROM=N: steps before #N are left out (the tree holds what they made: a copy saved by RENUT_POST_TO=N-1);
# RENUT_POST_TO=N: the run ends after step #N; RENUT_POST_FRESH=1: the --restore steps are left out (a tree straight from
# the generator has nothing of theirs to take back). None set: every step, as before.
_STEP = [0]
_POST_FROM = int(os.environ.get('RENUT_POST_FROM', '0') or 0)
_POST_TO = int(os.environ.get('RENUT_POST_TO', '0') or 0)
_POST_FRESH = os.environ.get('RENUT_POST_FRESH') == '1'


def run(*args):
    # Port 683 (prototype-nx, 2026-11-27, build time): each step's time, to find the slow ones (a whole post_codegen took
    # 2311 s against the generator's 124 s there). Grep the build log for "post_codegen: step". Prints only.
    _STEP[0] += 1
    n = _STEP[0]
    name = f'{os.path.basename(args[0])} {" ".join(a for a in args[1:] if a.startswith("--"))}'
    if n < _POST_FROM or (_POST_FRESH and '--restore' in args):
        print(f'post_codegen: step #{n} {name} left out (RENUT_POST_FROM / RENUT_POST_FRESH)', flush=True)
        return
    start = time.monotonic()
    # (Port 1051: a module's run of this script counts its own steps from 1: the three switches are not for it.)
    env = ({k: v for k, v in os.environ.items() if k not in ('RENUT_POST_FROM', 'RENUT_POST_TO', 'RENUT_POST_FRESH')}
           if os.path.abspath(args[0]) == os.path.abspath(__file__) else None)
    result = subprocess.run([sys.executable, *args], cwd=ROOT, env=env)
    print(f'post_codegen: step #{n} {name} {time.monotonic() - start:.1f} s', flush=True)
    if result.returncode != 0:
        sys.exit(f'post_codegen: {os.path.basename(args[0])} failed ({result.returncode})')
    if _POST_TO and n >= _POST_TO:
        print(f'post_codegen: stopped after step #{n} (RENUT_POST_TO)', flush=True)
        sys.exit(0)


def game_xex():
    """Port 412 (2026-11-30; tekken6-nx v1.0.1's game_xex, github.com/xsaja/tekken6-nx 6b29114e): the executable the
    manifest names (app/renut_manifest.toml's file_path, relative to app/), so a port whose game folder lives outside
    the repository gets it too. Without it ro_constants ran without --xex and folded the loads of the XEX's import
    records into constants (not exact: Tekken 6 counted 478). Hardened: no manifest, no file_path in it, or no file
    there, and it is app/assets/default.xex, as before."""
    fallback = os.path.join(APP, 'assets', 'default.xex')
    try:
        manifest = open(os.path.join(APP, 'renut_manifest.toml'), encoding='utf-8').read()
    except OSError:
        return fallback
    m = re.search(r'^\s*file_path\s*=\s*"([^"]+)"', manifest, re.M)
    if not m:
        return fallback
    path = os.path.normpath(os.path.join(APP, m.group(1)))
    return path if os.path.isfile(path) else fallback


def module_passes():
    """Port 692 (Street12-NX v0.91.0, 2026-11-28): {normcase(module folder): (its image dump, its XEX)} for each [[modules]]
    entry of app/renut_manifest.toml whose dump the generator wrote (out/renut_image.<XEX file stem>.bin, which
    project_recompiler.cpp writes beside the main dump). Hardened: no manifest, a block without out_directory_path or
    file_path, or a dump or XEX that is not there: that module is not in the answer (it gets its store cards only,
    as before)."""
    try:
        text = open(os.path.join(APP, 'renut_manifest.toml'), encoding='utf-8').read()
    except OSError:
        return {}
    found = {}
    for block in re.split(r'(?m)^\s*\[\[modules\]\]\s*$', text)[1:]:
        block = re.split(r'(?m)^\s*\[', block, maxsplit=1)[0]
        out = re.search(r'(?m)^\s*out_directory_path\s*=\s*"([^"]+)"', block)
        path = re.search(r'(?m)^\s*file_path\s*=\s*"([^"]+)"', block)
        if not out or not path:
            continue
        xex = os.path.normpath(os.path.join(APP, path.group(1)))
        stem = os.path.splitext(os.path.basename(xex))[0]
        image = os.path.join(os.path.dirname(IMAGE), 'renut_image.' + stem + '.bin')
        if os.path.isfile(image) and os.path.isfile(xex):
            found[os.path.normcase(os.path.normpath(os.path.abspath(os.path.join(APP, out.group(1)))))] = (image, xex)
    return found


def tool(name):
    return os.path.join(ROOT, 'tools', name)


def per_game_list(name, step):
    """Port 747: app/config/NAME, or None (said once) when this game has none: its step is skipped."""
    path = os.path.join(APP, 'config', name)
    if os.path.isfile(path):
        return path
    print(f'post_codegen: no app/config/{name}: {step} skipped (a list measured per game)', flush=True)
    return None


def main():
    global IMAGE
    gen = sys.argv[sys.argv.index('--gen') + 1] if '--gen' in sys.argv else GEN
    scratch = os.path.abspath(gen) != os.path.abspath(GEN)  # a copy for measurements: no flavour file
    # Port 692: --image / --xex, a game's other module (its own image dump and XEX; module_passes).
    module_run = '--image' in sys.argv
    module_name = os.path.basename(os.path.normpath(gen))
    if module_run:
        IMAGE = os.path.abspath(sys.argv[sys.argv.index('--image') + 1])
    xex_arg = os.path.abspath(sys.argv[sys.argv.index('--xex') + 1]) if '--xex' in sys.argv else None
    pch = gen_file(gen, 'pch.h')
    if not os.path.isfile(IMAGE):
        sys.exit('post_codegen: out/renut_image.bin is missing (the image dump of the code generator): run the PC '
                 'build through tools\\pc_env.bat, which sets REXGLUE_DUMP_IMAGE, or set it for one codegen run')
    xex = xex_arg or game_xex()  # port 412 (port 692: a module run names its own)
    # banjo-nx (2026-10-29): and the title update's patch next to it (the image is the patched one).
    xexp = xex + 'p'
    if os.path.isfile(xexp) and os.path.getmtime(xexp) > os.path.getmtime(IMAGE):
        sys.exit('post_codegen: out/renut_image.bin is older than app/assets/default.xexp: run the code generator with '
                 'REXGLUE_DUMP_IMAGE set (tools\\pc_env.bat does) so it writes the dump of the patched image again')
    if os.path.isfile(xex) and os.path.getmtime(xex) > os.path.getmtime(IMAGE):
        sys.exit('post_codegen: out/renut_image.bin is older than app/assets/default.xex: run the code generator with '
                 'REXGLUE_DUMP_IMAGE set (tools\\pc_env.bat does) so it writes the dump again')
    os.environ.setdefault('REXSDK_DIR', os.path.join(ROOT, 'sdk'))
    # Port 762: code that other versions of these steps have been over (looked at before the first step changes it).
    tools_now = codegen_stamp.digest(os.path.join(ROOT, 'tools'))
    tree = codegen_stamp.state(gen, tools_now)
    # tabletennis-nx (2026-12-11; wik-nx's handoff 03): the build's codegen command (app/CMakeLists.txt, --from-build) runs this
    # script after the generator even when the generator wrote nothing (its own stamp unchanged). A second pass over a processed
    # tree gave Wik a tree that crashed at boot. So with --from-build and a tree these very steps have finished, no step runs
    # again. A run by hand (no --from-build) does every step, as before (a changed list needs it).
    if '--from-build' in sys.argv and not module_run and not _POST_FROM and tree == 'same':
        print('post_codegen: these steps have been over this code already and the generator wrote nothing new: not run again '
              '(run tools/post_codegen.py by hand to redo them)', flush=True)
        keep_unchanged_times(gen)
        return
    # (From here on the tree is in the middle of the steps: its stamp goes, so that a run stopped half-way is not taken for a finished
    # one by the next build. codegen_stamp.note writes it again at the end.)
    finished = os.path.join(gen, codegen_stamp.NAME)
    if os.path.isfile(finished):
        os.remove(finished)
    # Port 1051 (smwos-nx F8, 2026-12-26): a run that goes on from a saved tree (RENUT_POST_FROM) finds the steps it leaves out in that tree,
    # the macros they put into the header too: the header stays, and there is nothing to warn of. It was put back as the generator wrote it.
    if tree == 'other' and not _POST_FROM:
        print(codegen_stamp.WARNING, flush=True)
        if os.environ.get('RENUT_POST_CODEGEN_STRICT') == '1':
            sys.exit(1)
    if not _POST_FROM and codegen_stamp.header(gen, tree) and tree == 'other':
        print('post_codegen: the generated header put back as it was before any step (post_codegen.pch)', flush=True)
    # cpu_aggressive (2026-10-16): the late rewrites below change statements the analyses parse (r1l for ctx.r1,
    # REX_LR_WRITE_SAME, computed gotos, hoisted checks): on a tree that was processed before they are taken back out
    # first, so every analysis sees the text it was written for. On a fresh codegen these find nothing.
    # nfsmw-nx (2026-12-05): port 469's guaranteed tail calls are the last step, so they come out first. Without this a
    # second run on a processed tree had localize_native.py copy `REX_MUSTTAIL return sub_X(ctx, base);` into the hot
    # copies as a statement that does not compile (NFSMW: 28 lines, after a new hook needed the copies made again).
    # nfsmw-nx (2026-12-12, port 739): now the base's `--restore` below, after the card runs that wrap them come out.
    # blur-nx (2026-11-11, CPU batch 1): the DC ZVA pairs come out before the cards (store_cards.py finds a dcbz by its
    # memset, and tools/localize_native.py knows the memset's store, not REX_DCBZ128).
    # renut-ultimate (2026-12-09, game-code idea 16): the generated tree's card runs are the very last step (after
    # tools/tail_calls.py, whose tail calls they wrap): out before anything else.
    run(tool('list_pop.py'), '--gen', gen, '--restore')  # port 2040: the very last step
    run(tool('half_vec.py'), '--gen', gen, '--restore')  # port 2042
    run(tool('newton_once.py'), '--gen', gen, '--restore')  # port 2043
    run(tool('card_pairs.py'), '--gen', gen, '--restore')  # batch 10, 5477: behind the reset guard
    run(tool('reset_guard.py'), '--gen', gen, '--restore')  # port 1288: behind all the others
    run(tool('card_spill.py'), '--gen', gen, '--restore')  # and its first step
    run(tool('card_order.py'), '--gen', gen, '--restore')  # port 1286: the one before them
    run(tool('fixed_ctx.py'), '--gen', gen, '--restore')  # game-code idea 267: the very last step
    run(tool('stack_vectors.py'), '--gen', gen, '--restore')  # game-code idea 268: the one before it
    run(tool('spin_waits.py'), '--gen', gen, '--restore')  # port 1188: the one before that
    run(tool('tiny_calls.py'), '--gen', gen, '--restore')  # game-code idea 254: the one before that
    run(tool('late_forms.py'), '--gen', gen, '--restore')  # game-code batch 4: the one before it
    run(tool('silent_stores.py'), '--gen', gen, '--restore')  # game-code idea 215: marked early, applied last
    run(tool('second_reads.py'), '--gen', gen, '--restore')  # port 1037: put back right before the liveness
    run(tool('interlocked.py'), '--gen', gen, '--restore')  # game-code idea 207: the last step
    run(tool('byte_loops.py'), '--gen', gen, '--restore')  # game-code ideas 181 to 185: a late step too
    run(tool('prefetch_ahead.py'), '--gen', gen, '--restore')  # game-code ideas 174 to 178: before the copies are made
    run(tool('vec_unaligned_loads.py'), '--gen', gen, '--restore')  # game-code ideas 159, 179: a late step too
    run(tool('dot_merge.py'), '--gen', gen, '--restore')  # game-code ideas 146, 149: a late step too
    run(tool('gen_card_runs.py'), '--gen', gen, '--restore')
    run(tool('tail_calls.py'), '--gen', gen, '--restore')  # port 739: the late step right before that one
    run(tool('r1_full_writes.py'), '--gen', gen, '--restore')  # game-code idea 41: a late step too
    run(tool('double_stores.py'), '--gen', gen, '--restore')  # game-code idea 86: a late step too
    run(tool('single_stores.py'), '--gen', gen, '--restore')  # game-code idea 88: a late step too
    run(tool('vec_dcbz_zva.py'), '--gen', gen, '--restore')
    # banjo-nx (2026-10-19): the store cards were the last step: out first.
    run(tool('store_cards.py'), '--gen', gen, '--restore')
    run(tool('stack_stores.py'), '--gen', gen, '--restore')  # game-code idea 92: its marks out too
    run(tool('switch_goto.py'), '--gen', gen, '--restore')
    run(tool('r1_local.py'), '--gen', gen, '--restore')
    run(tool('lr_preserve.py'), '--gen', gen, '--out', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs'), '--restore')
    run(tool('flush_hoist.py'), '--gen', gen, '--restore')
    # Package 27's codegen round: the inline copies of tiny leaves and the hot declarations come out first too (the
    # analyses read calls by name and functions by their definition line).
    run(tool('inline_leaves.py'), '--gen', gen, '--restore')
    run(tool('vsel_neon.py'), '--gen', gen, '--restore')
    run(tool('hot_layout.py'), '--gen', gen, '--restore')
    # sasrt-nx (2026-11-12, its idea 2; port 121): the forwarded stack-slot vector loads out too (put back below).
    run(tool('stack_forward.py'), '--gen', gen, '--restore')
    # ssasr-nx (2026-11-27, loads batch, idea 4): the guest reloads forwarded across calls out too (put back below).
    run(tool('call_reloads.py'), '--gen', gen, '--restore')
    # renut-ultimate (2026-11-16, port 144): the negated fused multiply-adds' macro out too (single_floats.py and
    # fma_single.py read the forms it wraps; put back below).
    run(tool('fnm_sign.py'), '--gen', gen, '--restore')
    run(tool('pch_no_volatile.py'), pch)
    # Port 692: a module run takes its own list, app/indirect_promotions.<its folder>.txt (a site list must name sites of
    # the tree it is applied to; none: no promotions there); the main tree app/indirect_promotions.txt.
    promotions = (os.path.join(APP, 'indirect_promotions.%s.txt' % os.path.basename(os.path.normpath(gen)))
                  if module_run else PROMOTIONS)
    run(tool('indirect_calls.py'), '--gen', gen, '--promote', promotions)
    # Port 1037: the same for the list of the places that need the PowerPC's lwsync on the A57 (none: nothing).
    order = os.path.join(APP, 'config', 'guest_order.%s.txt' % module_name if module_run else 'guest_order.txt')
    # REQUIRED with pch_no_volatile.py: without barriers GCC turns guest polling loops into infinite loops.
    # ssasr-nx (2026-11-26, batch 4 row 24): REX_LOOP_BARRIER_W back to the plain form first (loop_barriers.py and the
    # copies know only that); tools/ssasr_loose_barriers.py marks them again at the end.
    run(tool('ssasr_loose_barriers.py'), '--gen', gen, '--restore')
    run(tool('dead_lr_stores.py'), '--gen', gen, '--restore')  # port 1058: an early step, put back before the calls are read again
    run(tool('ssasr_stale_census.py'), '--gen', gen, '--restore')  # batch 4: its _R exit restores back too
    run(tool('loop_barriers.py'), gen)
    run(tool('pch_cold_traps.py'), pch)
    # Undo and redo in one pass: a function hooked since the last run (a new native) must be called through its hook
    # again. --redo writes only the files that change, so the build does not recompile the others.
    run(tool('direct_calls.py'), '--redo', '--gen', gen)
    # Port 1058 (tw2de_nx F7): in a tree without elide_lr_stores, the return addresses nothing reads. Here, where the calls of hooked functions
    # have just been told apart; the steps behind it see an elide_lr_stores tree. RENUT_DEAD_LR_STORES=0: none left out.
    run(tool('dead_lr_stores.py'), '--gen', gen)
    run(tool('guest_cas.py'), '--gen', gen)
    # blur-nx (2026-11-16, the 15 ms batch, #164 / #165): sync, lwsync and eieio with the PowerPC's orderings (lwsync
    # `dmb ishld` + `dmb ishst`, eieio `dmb ishst` on AArch64; g_rex_guest_fence_full puts the full fence back).
    run(tool('guest_fences.py'), '--gen', gen)
    run(tool('flush_mode_flow.py'), '--redo', '--gen', gen, '--image', IMAGE, '--tomls', *HOOK_TOMLS)
    run(tool('vec_byteswap.py'), '--gen', gen)
    run(tool('pch_neon_shuffles.py'), pch)
    # --xex: loads of the XEX's import records (kernel variable addresses the loader writes) stay loads (from
    # peggle2-nx, 2026-10-15; found by futari-nx: 77 such loads were folded here).
    xex = xex_arg or game_xex()  # port 412: the manifest's executable (port 692: a module run names its own)
    run(tool('ro_constants.py'), '--gen', gen, '--image', IMAGE, *(['--xex', xex] if os.path.isfile(xex) else []))
    run(tool('float_loads.py'), '--gen', gen)
    run(tool('frame_traffic.py'), '--gen', gen)
    run(tool('loop_locals.py'), '--gen', gen)
    run(tool('leaf_locals.py'), '--gen', gen)
    # From sasrt-nx's codegen round of 2026-10-14 (each in its own tool, tested in sdk/tests), in its order.
    run(tool('vperm_one_source.py'), '--gen', gen)
    # fp_sign_ops: exact while the game never selects round-up / round-down (banjo_diag_runtime_census, 2026-10-14:
    # 24 guest FPSCR writes to nearest, 10 toward zero, 0 up or down in 345 s to the level).
    run(tool('fp_sign_ops.py'), '--gen', gen)
    # Port 1043 (Street12-NX F7): a module run keeps its tables apart; they were written over the main tree's.
    run(tool('leaf_dead_stores.py'), '--gen', gen, '--image', IMAGE,
        *(['--live-out', os.path.join(ROOT, 'out', 'leaf_live_out.%s.json' % module_name)] if module_run else []))
    run(tool('single_floats.py'), '--gen', gen)
    run(tool('inline_memcalls.py'), '--gen', gen)
    run(tool('vec_unaligned_stores.py'), '--gen', gen)
    # blur-nx (2026-11-11): stvewx / stvehx lanes read from the register, not stored to the stack and loaded back (the
    # A57 cannot forward the wider store; sdk/include/rex/ppc/vec_lane.h, checked on the device by the forms
    # self-check). Before the localized copies, so they take the same form.
    run(tool('vec_lane_index.py'), '--gen', gen)
    # blur-nx (2026-11-11, CPU batch 1, "optimise the hell out of CPU ... in large
    # batches"): docs/vector-store-ideas.md VS-27, VS-08, VS-25 and docs/vector-ideas-2.md VX-20, VX-21, each exact and
    # checked by the app's forms self-check on the device. Before the localized copies, so they take the same forms.
    run(tool('vec_cvt_fixed.py'), '--gen', gen)      # vcfsx / vcfux with a scale: one SCVTF / UCVTF #n
    run(tool('vec_prefetch_line.py'), '--gen', gen)  # a guest dcbt prefetches the whole 128-byte line
    run(tool('vec_lvlx_splat.py'), '--gen', gen)     # lvlx + vspltw 0: one 4-byte load (where the lvlx is dead after)
    run(tool('vec_shift_whole.py'), '--gen', gen)    # vsrw / vsraw as one vector shift; vslw without the dead clamp
    # banjo-nx (2026-10-16, CPU codegen agent): the read-only constants ro_constants.py could not see because a label
    # stood between the base register's constant and the load (loop heads): followed over the control-flow graph.
    run(tool('ro_constants_cfg.py'), '--gen', gen, '--image', IMAGE, *(['--xex', xex] if os.path.isfile(xex) else []))
    # banjo-nx (2026-10-15): guest register writes no instruction can read, on leaf_dead_stores.py's analysis; before
    # the localized copies, so each copy is made from the same statements as its function.
    # On since 2026-10-15 (the eighteenth package), after its crash was found (the parser missed the mid-asm hooks'
    # conditional gotos and register arguments) and the PC intro route ran clean with the poison build.
    # BANJO_DEAD_DEFS_OFF=1 takes any earlier run's rewrites back out instead (--restore-only).
    if os.environ.get('BANJO_DEAD_DEFS_HOLD'):  # tools/dead_defs_bisect.py has set the files: leave them
        print('post_codegen: dead_ctx_defs.py held (BANJO_DEAD_DEFS_HOLD)')
    elif os.environ.get('BANJO_DEAD_DEFS_OFF'):
        run(tool('dead_ctx_defs.py'), '--gen', gen, '--restore-only')
    else:
        run(tool('dead_ctx_defs.py'), '--gen', gen, '--image', IMAGE,
            *([] if os.environ.get('BANJO_DEAD_DEFS_NO_ABI') else ['--abi-indirect']))
    # cpu_aggressive A: a loop header's flush-mode check in front of the loop (178 loops; the copies below get it too).
    # Switch back: BANJO_GEN_FLUSH_HOIST=OFF (REX_FLUSH_HOIST_OFF: the original check in the loop again).
    run(tool('flush_hoist.py'), '--gen', gen)
    # sasrt-nx (2026-11-11, port 73; its machine-copy idea 43 B3): vupkd3d128 type 0 as one NEON table lookup (before
    # the copies, so they get it too; REX_VUPKD3D_LANES: the four lane lines).
    run(tool('vupkd3d_neon.py'), '--gen', gen)
    # sasrt-nx (2026-11-11, port 72; its machine-copy idea 43 F1-F4): vrsqrtefp, vrefp, vlogefp, vmaddfp and vnmsubfp as
    # macros (their default is the expression the generator writes; CMake SASRT_VMX_FAST_ESTIMATES / SASRT_VMX_FUSED_MADD,
    # ON, give the faster AArch64 forms). Before the copies, so they get the macros too.
    run(tool('vmx_float_macros.py'), '--gen', gen)
    # blur-nx (2026-11-12): fmadds / fmsubs / fnmadds / fnmsubs rounded once in
    # single precision, as the Xenon does (sdk/include/rex/ppc/fma_single.h; not bit-exact to the double rounding the
    # generator wrote; CMake BLUR_FMADDS_SINGLE=OFF gives it back). Before the copies, so they take the same form.
    run(tool('fma_single.py'), '--gen', gen)
    # renut-ultimate (2026-11-16, port 144; tw2de_nx's fnmadd / fnmsub fix): the negated fused multiply-adds as
    # REX_FNEG_FUSED(...), the plain negation by default (the same code); CMake TW2DE_FNMADD_SIGN=ON (off by default)
    # gives the PowerPC's sign of zero and NaN (sdk/include/rex/ppc/fpu_fma.h). After fma_single.py, before the copies.
    run(tool('fnm_sign.py'), '--gen', gen)
    # ssasr-nx (2026-11-26, the non-exact batch): the single operations single_floats.py could not prove single as
    # REX_F*S_L macros, the same expression by default; CMake SSASR_RELAXED_FLOATS (REX_SSASR_SINGLE_LOOSE) computes them
    # in float on the inputs rounded to single. Before the copies, so they take the same forms.
    run(tool('ssasr_float_loose.py'), '--gen', gen)
    # sasrt-nx (2026-11-12, its docs/cpu-moonshots-1112.md idea 2; port 121): a vector load of a stack slot that four
    # 4-byte stores of the same block just wrote takes the stored values (the stores stay; REX_STACK_FWD4 checks the
    # address, REX_STACK_FWD_VERIFY compares with the real load in the hooked builds). Before the copies, so they take
    # the same form. REX_STACK_FWD_OFF (compile time): the original loads.
    run(tool('stack_forward.py'), '--gen', gen)
    # blur-nx (2026-11-13, M-23 of docs/cpu-moonshots-50-1113.md): float_loads.py again, now with the any-mode pairs
    # (CG-13: the helpers are the plain conversions, so their loads and stores go through the vector unit too), and the
    # plain single loads the steps above made after its first run (single_floats.py turns proven any-mode loads into
    # plain ones: 10,239 sites were left in the integer form). After ro_constants_cfg.py and dead_ctx_defs.py, before
    # the copies (so they take the same forms) and store_cards.py (which marks the new stores' cards). renut-ultimate
    # (2026-11-13): after port 121's stack_forward.py, which then sees the stores as port 121 measured them.
    run(tool('float_loads.py'), '--gen', gen, '--any-mode', '--doubles')  # #231: lfd too (2026-11-17)
    # blur-nx (2026-11-13, docs/cpu-near-exact-50-1113.md, the user's choice of near-exact ideas): the forms a near-exact
    # switch changes as helpers whose default is the generator's expression (#42: vmaxfp / vminfp as rex::ppc::VMaxFp /
    # VMinFp, sdk/include/rex/ppc/diet_ops.h). Before the copies, so they take the same forms.
    run(tool('near_exact.py'), '--gen', gen)
    # ssasr-nx (2026-11-27, loads batch; the user's idea 4, "knowing what a call can write"): a guest reload after a call
    # takes the value its block read or wrote before the call, when the callee's write summary (whole-program, exact)
    # cannot reach that address (REX_CALL_FWD_<T>; REX_CALL_FWD_OFF: the loads; checked with REX_STACK_FWD_VERIFY in the
    # hooked builds). Last before the liveness and the copies, so the copies take the same form. SSASR_CALL_RELOADS=0:
    # not run. renut-ultimate: only with SSASR_CALL_RELOADS=1 (exact, but 103 sites and no measured gain in ssasr-nx).
    # Game-code idea 6 (2026-12-09, batch 1; docs/game-code-ideas.md): was on by default.
    # Port 975 (banjo-nx's sync, 2026-12-19): OFF by default again.
    # call_reloads.py's CALL pattern knows sub_<ADDRESS> calls only, so a call of a NAMED generated function (rex_<name>,
    # a game whose code generation names functions: N&B has thousands) is invisible to summarise and forward, and a
    # value read before it is used after it (N&B's sub_82C8AC28: the end pointer rex_strtoxl writes through r4 into
    # 80(r1); its PC self-check, RexCallFwdMismatch, found 4,650 wrong forwards at start-up). Beautiful Katamari calls
    # only __savevmx / __restvmx by name and none of its 520 forwards crosses one, but the rule is general.
    # Port 976 (2026-12-19): call_reloads.py now sees every call (named functions summarised, unknown names and named hooks
    # as ALL; RENUT_CALL_RELOADS_NAMED). Katamari's output is byte-identical; N&B's strtol forwards are gone.
    # Port 977 (2026-12-19): ON by default again, with port 976's tool.
    # SSASR_CALL_RELOADS=0: not run.
    if os.environ.get('SSASR_CALL_RELOADS', '1') != '0':
        run(tool('call_reloads.py'), '--gen', gen)
    if not scratch:
        # sasrt-nx (2026-11-12, its calling-convention stages 1-1d; port 121): whole-program liveness with the vector
        # registers, right before the copies are made from this same text (localize_native.py checks the stamp):
        # what a real call need not hand over, the vector LiveOut, the scratch vectors dead after an indirect call.
        # renut-ultimate (2026-12-09, game-code idea 81): the strict r1 proof before the copies are made (they keep r1
        # across the calls of the functions it proves); made again below for tools/r1_local.py.
        # renut-ultimate (2026-12-09, game-code idea 92; blur-nx's #215): the stores into the stack through a pointer
        # other than r1 (an argument every caller points into its frame, a register made from r1 before a label)
        # marked REX_SD(...), which store_cards.py leaves without a card. Before the steps whose outputs are stamped
        # with the tree's text (RENUT_STACK_STORES=0: no marks).
        run(tool('stack_stores.py'), '--gen', gen, '--image', IMAGE)
        # renut-ultimate (2026-12-09, game-code idea 93): every link-register write-back proven to store the value
        # ctx.lr holds compiles to nothing (REX_LR_WRITE_SAME; PC verify builds check each, REX_LR_WRITE_SAME_CHECK),
        # with the indirect-call assumption checked (--validate-indirect), before the copies so they take it too.
        # It was cpu_aggressive D's per-function choice after the copies (an empty list here: no site). Before the
        # stamped steps. RENUT_LR_WRITE_SAME_ALL=0: the choice list after the copies, as before.
        if LR_WRITE_SAME_ALL:
            run(tool('lr_preserve.py'), '--gen', gen, '--out', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs'),
                '--assume-indirect', '--validate-indirect', IMAGE, '--rewrite')
        # renut-ultimate (2026-12-10, game-code idea 111): the proof under the generated code's own assumption
        # (REX_R1_ASSUMED: indirect calls, imports and hooks return with r1 unchanged), before the copies, which take
        # it for their r1 reloads (idea 81) and returns (idea 99). RENUT_LOCALIZE_R1_ASSUMED=0: the strict one only.
        # (Port 1045: both from one reading of the tree, r1_preserve.py --out-indirect.)
        run(tool('r1_preserve.py'), '--gen', gen, '--out', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'strict'),
            *(['--out-indirect', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'assumed_early')]
              if os.environ.get('RENUT_LOCALIZE_R1_ASSUMED', '1') != '0' else []))
        # renut-ultimate (2026-12-13, game-code ideas 174 to 178): the lines a guest pointer's target is about to miss, asked
        # for at the pointer's load (app/src/cpu/hot/prefetch_ahead.txt, a game's own, from its cache-miss census). Here, so
        # that the liveness below and the copies see the statements.
        run(tool('prefetch_ahead.py'), '--gen', gen)
        # Game-code idea 215: the stores that mostly change nothing (app/src/cpu/hot/silent_stores.txt, a game's own list, from
        # its census), marked here so that the copies have the marks; silent_stores.py --apply below puts the test there.
        run(tool('silent_stores.py'), '--gen', gen, '--mark')
        # Port 1037 (clos2-nx, 2026-12-26; needed with pch_no_volatile.py, as loop_barriers.py is): a word the guest reads twice in
        # a row is read twice (another thread writes it; the host's compiler merged the two), and the lwsyncs of a game's own list.
        # Here, so that every step above sees the text it knows and the copies take the form. RENUT_SECOND_READS=0: none.
        run(tool('second_reads.py'), '--gen', gen, '--order', order)
        run(tool('reg_liveness.py'), '--gen', gen, '--image', IMAGE)
        run(tool('hand_live_out.py'), '--gen', gen)  # game-code idea 188: the hand natives leave live registers only
        # The localized native copies (app/generated/hot, from sa2-nx): made from the text as it stands after every
        # step above, so each copy matches the function the build compiles. The list is app/src/cpu/hot/localized.txt;
        # direct_calls.py (above) has already sent the callers of those functions through their hooks.
        # 2026-10-22: and the bulk list (app/src/cpu/hot/localized_bulk.txt, from the console profiles: tools/switch_hot_bulk.py).
        run(tool('localize_native.py'), '--gen', gen, '--list', '--bulk')
        asks = prefetch_ahead.placed(gen)  # port 1856: the early fetches in the copies, counted; the steps below must not lose them unseen
        # Port 687 (prototype-nx, 2026-11-28; exact): the copies' scalar vpkd3d128 type-2 packs as one NEON call
        # (app/src/cpu/hot/renut_pack.h). The copies are made again by every run of the step above, so RENUT_PACK2101010_OFF=1
        # (skip this step) needs no restore.
        if os.environ.get('RENUT_PACK2101010_OFF') != '1':
            run(tool('pack2101010_neon.py'), '--hot', os.path.join(gen, 'hot'))
        # cpu_aggressive B: the XAudio limiter's copy computes log10 only where the dB value is read (the recompiled
        # original stays as it is: the hook's guard compares the two). Switch back: BANJO_HOT_LAZY_LOG10=OFF
        # (-DBANJO_LAZY_LOG10_ON=0) or the key banjo_cpu_native_sub_82B6A678.
        if os.path.isfile(os.path.join(gen, 'hot', 'n_82B6A678.h')):
            run(tool('limiter_lazy_log10.py'), '--hot', os.path.join(gen, 'hot'))
        # renut-ultimate (2026-12-09, game-code idea 25): the copies the PGO run (pgo-inplace/) never entered stay out
        # of .text.hot (app/generated/hot/banjo_hot_cold.h; RENUT_PGO_COLD_COPIES=0: none).
        run(tool('pgo_cold_copies.py'), '--gen', gen)
    # cpu_aggressive C: the script interpreters' jump-table dispatch threaded into each handler (computed gotos, GCC
    # cross-jumping off for these functions only). Switch back: REX_SWITCH_THREAD_OFF / REX_SWITCH_GOTO_OFF.
    init_cpp = gen_file(gen, 'init.cpp')
    init_text = open(init_cpp, encoding='utf-8', errors='ignore').read() if os.path.isfile(init_cpp) else ''
    if 'sub_8299D480' in init_text:
        run(tool('switch_goto.py'), '--gen', gen, '--thread', '--only',
            'sub_8299D480,sub_829A75E8,sub_8299E2E8,sub_82C3D4E8,sub_829AA068')
    # cpu_aggressive D: proven link-register write-backs (the value ctx.lr already holds) compile to nothing on the
    # Switch; REX_LR_WRITE_SAME_CHECK (PC verify) tests every one. Before r1_local.py (its patterns name ctx.r1).
    proofs = os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', *([module_name] if module_run else []))  # (port 1043: a module's apart)
    # Port 747 (Project G.E.C.K., 2026-12-11): a per-game list the game does not have (these three are measured per game;
    # a port that removed Katamari's and has no own yet) ended the run here with a traceback. Its step is skipped and said.
    if not LR_WRITE_SAME_ALL and per_game_list('lr_write_same_choice.json', 'lr_preserve.py'):
        run(tool('lr_preserve.py'), '--gen', gen, '--out', proofs, '--assume-indirect', '--rewrite',
            '--only-file', os.path.join(APP, 'config', 'lr_write_same_choice.json'))
    # cpu_aggressive E: r1 as a local mirror in the functions where it compiles cheaper (app/config/r1_local_choice.json),
    # on the whole-program proof that callees return with r1 unchanged. REX_R1_CHECK (PC verify) tests the assumed
    # calls, REX_R1_STRICT reloads after them, REX_R1_LOCAL_OFF is the original code.
    # blur-nx (2026-11-13, near-exact #9): with BLUR_NX_R1_ASSUME=1 in the environment, the assumed proof also takes a
    # function as preserving unless its own body fails (r1_preserve.py --near-exact); the strict one stays a proof, so
    # REX_R1_CHECK (PC) tests every call the assumption covers. (Port 1045: both from one reading of the tree.)
    run(tool('r1_preserve.py'), '--gen', gen, '--out', os.path.join(proofs, 'strict'), '--out-indirect', os.path.join(proofs, 'assumed'),
        *(['--near-exact'] if os.environ.get('BLUR_NX_R1_ASSUME') == '1' else []))
    if per_game_list('r1_local_choice.json', 'r1_local.py'):  # port 747
        run(tool('r1_local.py'), '--gen', gen, '--proof-strict', os.path.join(proofs, 'strict', 'r1_preserve.json'),
            '--proof-assumed', os.path.join(proofs, 'assumed', 'r1_preserve.json'),
            '--only-file', os.path.join(APP, 'config', 'r1_local_choice.json'))
    # Package 27's codegen round (docs/codegen-enhancements.md), last, on the final text: VMX vsel as one NEON bit select
    # (REX_VSEL_OFF), the console profile's functions declared hot so the linker gathers them (REX_HOT_LAYOUT_OFF), and
    # inline copies of the tiny leaf functions each file calls in another (REX_INLINE_LEAVES_OFF), the last of all.
    run(tool('vsel_neon.py'), '--gen', gen)
    run(tool('hot_layout.py'), '--gen', gen, '--list', os.path.join(APP, 'config', 'hot_functions.txt'))
    hot_edges = per_game_list('hot_edges.txt', 'inline_leaves.py --hot')  # port 747
    run(tool('inline_leaves.py'), '--gen', gen, *(['--hot', hot_edges] if hot_edges else []))
    # banjo-nx (2026-10-19, CPU proposal 1): the store cards, after everything else (the inline copies included): every
    # store outside the stack marks its page for Renut's cached vertex and index copies (REX_STORE_CARDS_OFF).
    run(tool('store_cards.py'), '--gen', gen)
    # dmc_devil-nx (DMC-12): and in the game's other modules (module_folders; DMC_MODULE_CARDS=0 skips them). They get
    # no other step, so their compare-and-swaps are still the generator's builtin: --raw-cas cards those too.
    # store_cards.py takes its own cards out before it puts them in, so a second run changes nothing.
    # Port 692 (Street12-NX): a module whose image dump and XEX are known (module_passes: the manifest's [[modules]] with
    # out/renut_image.<XEX stem>.bin beside the main dump) gets this whole script on its own folder instead, every exact
    # step with its own image (a scratch run: no machine copies, no flavour file); its store cards come at its end, with its
    # compare-and-swaps already through guest_cas.py. STREET12_MODULE_PASSES=0: store cards only, as before. A module run
    # (--image) does not look for modules of its own.
    passes = {}
    if not scratch and not module_run and os.environ.get('STREET12_MODULE_PASSES', '1') != '0':
        passes = module_passes()
    for folder in module_folders(gen, scratch):
        known = passes.get(os.path.normcase(folder))
        if known:
            print(f'post_codegen: module {os.path.basename(folder)}: every exact step on its own image {known[0]}')
            run(os.path.abspath(__file__), '--gen', folder, '--image', known[0], '--xex', known[1])
        else:
            run(tool('store_cards.py'), '--gen', folder, '--raw-cas')
            run(tool('fixed_ctx.py'), '--gen', folder)  # port 1042: see below
    # blur-nx (2026-11-11, CPU batch 2, docs/vector-store-ideas.md VS-14): in the copies, one card check per group of
    # card stores to the same base in a straight stretch (two at its end: the lowest and highest offset's page).
    run(tool('card_groups.py'), '--gen', gen)
    # blur-nx (2026-11-11, CPU batch 2, docs/vector-ideas-2.md VX-15 / VX-14): in the copies' f_ bodies only (the o_
    # bodies stay the guard's reference), two or four broadcast dot products merged by vmrghw / vmrglw as one
    # pairwise-add tree (sdk/include/rex/ppc/vec_batch2.h).
    run(tool('vec_dp_merge.py'), '--gen', gen)
    # renut-ultimate (2026-12-13, game-code ideas 146 and 149): the same whatever register holds the dot products, and a matrix
    # product's rows without its transposition, in the generated functions and the copies' f_ bodies.
    run(tool('dot_merge.py'), '--gen', gen)
    # (2026-12-13, game-code ideas 159 and 179): the compiler's unaligned vector loads (lvlx, lvrx, vor) as one load, its spread
    # words (lvlx, vspltw) as one word.
    run(tool('vec_unaligned_loads.py'), '--gen', gen)
    # blur-nx (2026-11-11, CPU batch 2, docs/vector-ideas-2.md VX-29 / VX-02): in the copies' f_ bodies, vupkd3d128 of a
    # zero register as 1.0 and vcuxwfp128 / vcsxwfp128 of a known splat as their constants.
    run(tool('vec_const_fold.py'), '--gen', gen)
    # blur-nx (2026-11-11, CPU batch 1, docs/vector-store-ideas.md VS-05): a 128-byte dcbzl as two DC ZVA (no read of
    # the line it zeroes). After store_cards.py, which finds the dcbz by its memset to put the card in front.
    run(tool('vec_dcbz_zva.py'), '--gen', gen)
    # blur-nx (2026-11-16, the 15 ms batch, CG-26): the files that write the guest FPSCR keep -ftrapping-math when the
    # rest gets -fno-trapping-math (a port's CMake option: Blur's BLUR_NO_TRAPPING_MATH); last, on the final text.
    run(tool('fp_env_files.py'), '--gen', gen)
    if scratch:
        run(tool('second_reads.py'), '--gen', gen, '--order', order)  # port 1037 (no copies here: any time will do)
        # Port 1042 (spongebob-nx F1, 2026-12-26): on the Switch the guest registers' address stays in x27 (CMake RENUT_FIXED_CTX) for
        # every function of the program, and this script stopped here for a game's other module, before the step that says so to the
        # compiler: the module's code used x27 for its own values and called the title's functions with them as the registers' address
        # (spongebob-nx: 279 such functions, wild addresses after 19 s). Changes nothing any other build compiles.
        if module_run:
            run(tool('fixed_ctx.py'), '--gen', gen)
        print(f'post_codegen: optimised codegen steps done on {gen}')
        return
    # the second batch's natives from their copies (app/src/cpu/hot/ssasr_natives.txt -> app/generated/hot/
    # ssasr_native_<FUNC>.h and ssasr_natives_all.h)
    run(tool('ssasr_native_gen.py'), '--list')
    # ssasr-nx (2026-11-26, the non-exact batch rows 4-5): the same exact rewrites (vector copies as bytes, stack loads
    # taking the stored value) in every copy's running form; last, after the generators that check a copy's text.
    run(tool('ssasr_copy_rewrites.py'))
    # batch 4 #28: a hand native's call in a copy without the reloads of what it stored, when the native ran.
    run(tool('ssasr_native_reloads.py'), '--gen', gen)
    # ssasr-nx (2026-11-26, batch 4): the stale-read census of the frame elisions (nothing without REX_SSASR_STALE_CENSUS);
    # last, after every step that writes the store and load macros.
    # batch 4 row 11: the redundancy census's hook at the top of every copy (nothing without REX_SSASR_MEMO_CENSUS).
    run(tool('ssasr_memo_census.py'))
    # batch 4 row 24: the barriers of loops that write guest memory as REX_LOOP_BARRIER_W (nothing with
    # REX_SSASR_LOOSE_BARRIERS), on the final text of the generated files and the copies.
    run(tool('ssasr_loose_barriers.py'), '--gen', gen)
    run(tool('ssasr_stale_census.py'), '--gen', gen)
    run(tool('miss_census.py'), '--gen', gen)  # game-code batch 3: last, it redefines the access macros
    # Port 469 (upstream ReXGlue SDK v0.12): a guest call in tail position as a guaranteed tail call; last of all, on the
    # final text, so no step above sees the new form (BANJO_GEN_TAIL_CALLS=0: none).
    # renut-ultimate (2026-12-09, game-code idea 41): r1's update forms write the whole register (RENUT_R1_FULL_WRITES=0:
    # none); after every step that reads those lines.
    run(tool('r1_full_writes.py'), '--gen', gen)
    # renut-ultimate (2026-12-09, game-code idea 99): a copy's returns without the r1 write-back where the context still
    # holds the value (the root preserves r1 by the strict proof and nothing in its copy writes ctx.r1 otherwise).
    # The copies are made again at each run (RENUT_R1_SAME_RETURNS=0: nothing).
    run(tool('r1_same_returns.py'), '--hot', os.path.join(gen, 'hot'),  # (game-code idea 111: the assumed proof)
        *(['--proof', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'assumed_early', 'r1_preserve.json')]
          if os.environ.get('RENUT_LOCALIZE_R1_ASSUMED', '1') != '0' else []))
    # renut-ultimate (2026-12-09, game-code idea 86): a stfd's double stored from the vector unit (RENUT_DOUBLE_STORES=0:
    # none); after the cards (its carded form marks its card as the 64-bit one does).
    run(tool('double_stores.py'), '--gen', gen)
    # renut-ultimate (2026-12-09, game-code idea 88): a plain conversion's single stored from the vector unit
    # (RENUT_SINGLE_STORES=0: none); after the cards, as idea 86.
    run(tool('single_stores.py'), '--gen', gen)
    run(tool('tail_calls.py'), '--gen', gen)
    # renut-ultimate (2026-12-09, game-code idea 16): store-card runs in the generated functions without a copy; after
    # the tail calls, which it wraps whole (RENUT_GEN_CARD_RUNS=0: none).
    run(tool('gen_card_runs.py'), '--gen', gen)
    # renut-ultimate (2026-12-13, game-code ideas 181 to 185): the compiler's inlined strcmp, strlen, memcmp, memcpy and
    # strcpy eight bytes at a time, in the generated functions and the copies.
    run(tool('byte_loops.py'), '--gen', gen)
    # renut-ultimate (2026-12-13, game-code idea 207): the interlocked loops (reference counts, locks) as one pair of
    # exclusives on the Switch.
    run(tool('interlocked.py'), '--gen', gen)
    run(tool('silent_stores.py'), '--gen', gen, '--apply')  # game-code idea 215
    # renut-ultimate (2026-12-14, game-code batch 4): the stack's 64-bit arithmetic and range, the shared way out of promoted
    # calls, shifts and cntlzw without a branch (RENUT_LATE_FORMS=0: none). Nothing reads the statements after it.
    run(tool('late_forms.py'), '--gen', gen)
    # renut-ultimate (2026-12-14, game-code idea 254): the copies' calls of tiny functions as those functions' own text, which is
    # final by now (RENUT_TINY_CALLS=0: none).
    run(tool('tiny_calls.py'), '--gen', gen)
    # renut-ultimate (2026-12-14, port 772): a Direct3D function the game links whose hook the port has to bind itself. Warns, never stops.
    run(tool('unhooked_d3d_check.py'), '--gen', gen)
    # renut-ultimate (2026-12-14, game-code idea 268): vectors in stack slots addressed as the other stack accesses are.
    # Port 1188 (mf2_nx, MasaGratoR, 2026-12-26): the polling loops listed in app/spin_waits.txt (none here) sleep on the word
    # they read (RENUT_SPIN_WAITS=0: none). The text is the statements' final one, the address macros are untouched.
    run(tool('spin_waits.py'), '--gen', gen)
    run(tool('stack_vectors.py'), '--gen', gen)
    # renut-ultimate (2026-12-14, game-code idea 267): the registers' address in a register of its own on the Switch; the text's very last step.
    run(tool('fixed_ctx.py'), '--gen', gen)
    # renut-ultimate (2026-12-17, port 906, game-code batch 8): the 27 universal codegen edits the predictor and the console kept
    # (tools/codegen_batch8.py; main thread -1.4 %, job -1.5 %, render -2.0 % on Beautiful Katamari). The last step that touches
    # app/generated, on the finished tree: every edit was written and tested against the text the steps above leave, so nothing runs
    # after it (the pch gets its macros, the hot copies their sites). RENUT_CODEGEN_BATCH8=0: none; RENUT_CODEGEN_BATCH8_OFF=i310,i412:
    # these edits off; RENUT_CODEGEN_BATCH8=i310,i412: only these. Not a scratch or module run (they return above).
    run(tool('codegen_batch8.py'), '--gen', gen)
    # Port 1291 (2026-12-27, game-code batches 9 and 10): the universal codegen edits of the thirteen agents' ideas that the predictor kept, in the
    # order they were judged in (tools/codegen_batch9.py, tools/batch9/). Behind batch 8, whose text they were written against, and in front of
    # the card steps below, which count what they find. RENUT_CODEGEN_BATCH9=0: none; RENUT_CODEGEN_BATCH9_OFF=i809,i541b: these edits off.
    run(tool('codegen_batch9.py'), '--gen', gen, '--image', IMAGE)
    # Port 1286 (2026-12-27): a vector store's and a dcbz's card behind the store, as every other store's is (tools/card_order.py; the steps
    # above know the old order, so it is behind them). RENUT_CARD_ORDER=0: left in front.
    # Port 2092 (2026-12-29): a game's other modules get the same marks (their stores reach the same objects and textures), and the tree's word that no store
    # reaches further than 256 bytes past a marked page (card_reach.h: app/src/cpu/card_reach.h) stands only when all of them have it.
    modules = module_folders(gen, scratch)
    for folder in (gen, *modules):
        card_pages.forget(folder)
    if os.environ.get('RENUT_CARD_ORDER', '1') != '0':
        for folder in (gen, *modules):
            run(tool('card_order.py'), '--gen', folder)
        # Port 1288: the loops of idea 272 (one block that clears the same fields of every object of a list) leave out the objects on pages nobody
        # stored to (cpu/reset_guard.h). It counts on the order above. RENUT_RESET_GUARD=0: none.
        if os.environ.get('RENUT_RESET_GUARD', '1') != '0':
            for folder in (gen, *modules):
                run(tool('card_spill.py'), '--gen', folder)
            run(tool('reset_guard.py'), '--gen', gen, *(x for folder in modules for x in ('--module', folder)))
            open_ones = [folder for folder in modules if not os.path.exists(os.path.join(folder, card_pages.REACH))]
            if open_ones:
                card_pages.forget(gen)
                print('post_codegen: card_reach.h taken back: %s' % ', '.join(open_ones))
            # Batch 10, idea 5477: a long store group's two cards, card_spill.py's work, by one look. RENUT_CARD_PAIRS=0: two looks.
            if os.environ.get('RENUT_CARD_PAIRS', '1') != '0': run(tool('card_pairs.py'), '--gen', gen)
    # Batch 10, ideas 3603x / 3604x: how sure each promoted virtual call's one target is, written into the copies' running forms (the same
    # tokens as before unless CMake RENUT_TRUSTED_CALLS is set). RENUT_TRUSTED_CALLS_TEXT=0: not written.
    run(tool('trusted_calls.py'), '--gen', gen, *(['--restore'] if os.environ.get('RENUT_TRUSTED_CALLS_TEXT', '1') == '0' else
                                                 ['--image', IMAGE, '--promoted', promotions]))
    # Port 1863 (2026-12-28, idea 3830): a dynamic_cast in the copies remembers its last answer (cpu/cast_sites.h); behind every step that reads the copies' calls.
    # RENUT_CAST_SITES=0: not written.
    if os.environ.get('RENUT_CAST_SITES', '1') != '0':
        run(tool('cast_sites.py'), '--gen', gen, '--image', IMAGE)
    # Port 2043 (brazuca-nx, xsaja, 2026-12-28): the second round of Newton of a game's own 1 / x, which this base's vrefp makes a round for nothing (every one of the 2^32
    # numbers tried): 18 of 69 cycles of a chain. RENUT_NEWTON_ONCE=0: not run.
    if os.environ.get('RENUT_NEWTON_ONCE', '1') != '0':
        run(tool('newton_once.py'), '--gen', gen)
    # Port 2042 (brazuca-nx, xsaja, 2026-12-28): 16-bit floats packed and unpacked four or two at once, not lane by lane with a branch each (rex/ppc/half_vec.h: the same
    # bits for every input). RENUT_HALF_VEC=0: not run.
    if os.environ.get('RENUT_HALF_VEC', '1') != '0':
        run(tool('half_vec.py'), '--gen', gen)
    # Port 2040 (brazuca-nx, xsaja, 2026-12-28): the pop of a guest lock-free list as one reservation, not a compare-and-swap (sdk/include/rex/ppc/list_pop.h: the
    # same head with another node behind it). Every game's are found; Beautiful Katamari has none. RENUT_LIST_POP=0: left as compares.
    if os.environ.get('RENUT_LIST_POP', '1') != '0':
        run(tool('list_pop.py'), '--gen', gen)
    # Port 1856: an early fetch whose statement a step behind the copies took away with its code (a loop nobody reads, say): said, the rule wants another place.
    lost = prefetch_ahead.gone(asks, prefetch_ahead.placed(gen))
    print('post_codegen: %d early fetches (app/src/cpu/hot/prefetch_ahead.txt) went away with code behind the copies%s' % (len(lost), ''.join('\n  ' + l for l in lost)))
    # Port 1225 (fh1-nx's idea, 2026-12-26): reads the finished tree only: a call of an inlined leaf that lost an argument ends the
    # build here with its name, not the game at its start (RENUT_CHECK_INLINED_ARGS=0: not asked).
    if os.environ.get('RENUT_CHECK_INLINED_ARGS', '1') != '0':
        run(tool('check_inlined_args.py'), '--gen', gen)
        run(tool('check_frame_word_args.py'), '--gen', gen)  # nfsmw-nx (2026-12-29): the frame's words, each in its own place
    config = open(os.path.join(APP, 'renut_config.toml'), encoding='utf-8').read()
    extras = [name for key, name in (('non_volatile_as_local', 'non-volatile locals'), ('non_argument_as_local', 'non-argument locals'),
                                     ('fp_mode_lookahead', 'fp mode lookahead'), ('div_inline', 'CPU rounds 1-3'))
              if re.search(r'^\s*' + key + r'\s*=\s*true', config, re.M)]
    # Written only when it changes (from sa2-nx): the file is a CMake configure dependency (app/CMakeLists.txt), and
    # rewriting it made every build re-run CMake, rebuild the generator and run the codegen again.
    text = 'optimised codegen' + (f' ({", ".join(extras)})' if extras else '')
    path = os.path.join(GEN, 'codegen_flavor.txt')
    try:
        old_text = open(path, encoding='utf-8').read()
    except OSError:
        old_text = None
    if old_text != text:
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    codegen_stamp.note(gen, tools_now, tree)  # port 762
    keep_unchanged_times(gen)
    print('post_codegen: optimised codegen steps done')
    # Port 2096 (rr6-nx and banjo-nx, 2026-12-29): one store nobody could read takes the reset guard and the short looks from the whole game, and only a line far up in the
    # log said so. The last word now.
    open_places = [p for p in (os.path.join(folder, card_pages.HOLES) for folder in (gen, *modules)) if os.path.exists(p)]
    if open_places:
        print('post_codegen: WARNING: this game runs without the reset guard (port 1288) and the short looks at page heads (port 2092): tools/card_pages.py could not settle %d '
              'stores (%s). Teach it their form, or send the lines to the base.' % (sum(sum(1 for _ in open(p, encoding='utf-8')) for p in open_places), ', '.join(open_places)), flush=True)
    if tree == 'other':
        print(codegen_stamp.WARNING, flush=True)


def generator_inputs(gen):
    """The inputs of the generator's build step besides the manifest (codegen.d, and the generator itself). Port 917
    (evil_within-nx dbd9f88a): the toml files the manifest includes (app/overrides.toml, app/perf_overrides.toml) are inputs
    too: a file kept at its old time was never older than the newest of the others, but an edited overrides file made it so
    and every build ran the generator again. RENUT_KEEP_TIMES_INCLUDES=0: the list as before."""
    app = os.path.dirname(gen)
    inputs = [os.path.join(app, 'renut_config.toml'), game_xex(),  # port 412
              os.path.join(app, 'config', 'renut_funcs.toml'),
              os.path.join(app, 'config', 'renut_hooks.toml')]
    if os.environ.get('RENUT_KEEP_TIMES_INCLUDES', '1') != '0':
        inputs += [os.path.join(app, 'overrides.toml'), os.path.join(app, 'perf_overrides.toml')]
    inputs.append(os.path.join(os.environ.get('REXSDK_DIR', os.path.join(ROOT, 'sdk')), 'out', 'win-amd64', 'rexglue.exe'))
    return inputs


def times_floor_needed():
    """Port 1184 (from mf2_nx, MasaGratoR, 2026-12-26: give_times_back): whether a kept file may not be older than the newest
    input of the generator's step. With that floor an edited hook list, overrides file or a rebuilt generator gave every
    generated file the edit's time, and the build compiled all of the game's code for a handful of files really changed.
    Ninja does not need it: the step has restat (CMake writes it), so ninja goes by its own record of the step, not by the
    files' times (tried with 1.13.2, by the build's own step and by hand: only what changed is compiled, and the next build
    has nothing to do). An older ninja left inputs known only from the depfile out of that record and would run the
    generator at every build: below 1.12, or for another build tool, the floor stays. RENUT_KEEP_TIMES_FLOOR=1: as
    before; =0: never."""
    want = os.environ.get('RENUT_KEEP_TIMES_FLOOR', '')
    if want in ('0', '1'):
        return want == '1'
    try:
        for cache in glob.glob(os.path.join(APP, 'out', '*', 'CMakeCache.txt')):
            m = re.search(r'^CMAKE_MAKE_PROGRAM:\w+=(.+?)\s*$', open(cache, encoding='utf-8', errors='replace').read(), re.M)
            if not m or 'ninja' not in os.path.basename(m.group(1)).lower():
                return True
            text = subprocess.run([m.group(1), '--version'], capture_output=True, text=True, timeout=20).stdout
            v = re.match(r'(\d+)\.(\d+)', text.strip())
            if not v or (int(v.group(1)), int(v.group(2))) < (1, 12):
                return True
    except (OSError, subprocess.SubprocessError):
        return True
    return False


def keep_unchanged_times(gen):
    """banjo-nx (2026-10-16): a CMake re-run (any new file under app/src) runs the code generator again, which writes
    every generated file anew; the steps above then give most of them exactly the text they had. A file whose text is
    the one of the last run gets its old modification time back, so ninja does not compile it again (a full rebuild of
    the 213 files is about 20 minutes on the PC). The times and hashes of the last run: app/generated/codegen.times.json."""
    import hashlib
    import json
    record = os.path.join(gen, 'codegen.times.json')
    try:
        old = json.load(open(record, encoding='utf-8'))
    except (OSError, ValueError):
        old = {}
    new = {}
    kept = 0
    # The inputs of the generator's build step besides the manifest (codegen.d, and the generator itself).
    inputs = generator_inputs(gen)  # port 917
    floor = max([os.stat(p).st_mtime_ns for p in inputs if os.path.isfile(p)] or [0]) if times_floor_needed() else 0  # port 1184
    paths = []
    for folder in (gen, os.path.join(gen, 'hot')):
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if name.endswith(('.cpp', '.h', '.inc')):
                paths.append(os.path.join(folder, name))
    for path in paths:
        if os.path.isfile(path):
            rel = os.path.relpath(path, gen).replace(os.sep, '/')
            digest = hashlib.blake2b(open(path, 'rb').read(), digest_size=16).hexdigest()
            entry = old.get(rel)
            if entry and entry[0] == digest:
                # Never older than an input of the generator's step (a newer generator binary, say): an old ninja would
                # then run the step again on every build (port 1184: times_floor_needed).
                when = max(entry[1], floor)
                os.utime(path, ns=(when, when))
                kept += 1
                new[rel] = [digest, when]
            else:
                new[rel] = [digest, os.stat(path).st_mtime_ns]
    # The generator also writes its manifest again on every run (the sdk_version stamp, the same text). It is an input
    # of its own build step (codegen.d): a manifest newer than the outputs kept above made every build run the
    # generator again. It gets a time a second before the oldest output (it was read before any of them was written).
    manifest = os.path.join(os.path.dirname(gen), 'renut_manifest.toml')
    if new and os.path.isfile(manifest):
        oldest = min(os.stat(os.path.join(gen, rel)).st_mtime_ns for rel in new)
        if os.stat(manifest).st_mtime_ns > oldest:
            os.utime(manifest, ns=(oldest, oldest))  # (an input as old as an output is not newer: ninja keeps it)
    with open(record, 'w', encoding='utf-8') as f:
        json.dump(new, f)
    print(f'post_codegen: {kept} of {len(new)} generated files unchanged since the last run (their old times kept)')


if __name__ == '__main__':
    main()
