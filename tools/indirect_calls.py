#!/usr/bin/env python3
"""Indirect calls: a census of where each one goes, and a direct call where it almost always goes to one place
(post-codegen step of the "optimised" codegen flavour; docs/enhancements.md, "The second CPU round of 2026-10-12",
candidate 6). Works on any ReXGlue port's generated code.

A `bctrl` (a virtual call, a call through a function pointer) is REX_CALL_INDIRECT_FUNC(ctr): a range check, a load
from the dispatch table, a null check and a call through a register, which the compiler can neither inline nor see
through. One in six call sites of SA2 is one (20,624).

1. Tagging. Every `bctrl` statement becomes
       REX_CALL_INDIRECT_FUNC_AT(0x<function>, <n>, <target expression>);
   with the function's address and the site's ordinal in it (stable across regenerations). On the Switch that is
   REX_CALL_INDIRECT_FUNC again. In the PC build it first reports the target to RexIndirectCensus when the census is
   on (g_rex_indirect_census, the app sets it from its diagnostic key), so a PC session yields, per site, how often
   it ran and where it went. (The name keeps "REX_CALL_INDIRECT_FUNC" in it: the other tools find it as before.)
2. Promotion. A list (app/indirect_promotions.txt, lines `<function> <n> <target>`, written by
   tools/indirect_promotions.py from a census file) turns a site into
       if (REX_PROMOTED_IS(ctr, 0x<target>u)) [[likely]] { REX_PROMOTED_CALL(0x<target>, sub_<target>);
           sub_<target>(ctx, base); } else { REX_CALL_INDIRECT_FUNC_AT(..); }
   The guard compares the very target, so the promoted call is the call the table would have made: the table holds
   sub_<target>, the hookable name (tools/direct_calls.py, which must run AFTER this step, makes the call
   __imp__sub_ where no hook exists, as for every other direct call). Any other target takes the old path.
   REX_PROMOTED_CALL is nothing on the Switch; in the PC build it counts itself (g_rex_promoted_calls) and calls
   RexPromotedMismatch when the table's entry for the target is not that function: the one assumption, tested on
   every promoted call a PC run makes. A target that is not a function of this tree, or a site the list names but
   the code no longer has, is an error: make the list again.
   A line of the list may name up to three targets (`<function> <n> <target> <target2> [<target3>]`, the most
   frequent first): the site then tests them in that order, each with its own guarded direct call, before the
   indirect one (third round of 2026-10-12: sites that go to two or three functions).

  python tools/indirect_calls.py --gen app/generated/default [--promote app/indirect_promotions.txt] [--check]
Idempotent; a changed list is applied by a new run (sites leave and enter the promoted form).
REX_INDIRECT_CENSUS_OFF (compile time) removes the census and the check from PC builds too; REX_PROMOTED_CALLS_OFF
makes every guard false, which leaves the indirect call (REX_PROMOTED_IS is the target comparison).
"""
import argparse
import os
import re
import sys

FUNC = re.compile(r'^DEFINE_REX_FUNC\((sub_([0-9A-F]{8}))\) \{$')
# banjo-nx (2026-11-19, the rebase on the ultimate base; handed to the base): every function, named ones too
# (a config's names: appMainDraw, rex_XInputGetKeystroke ...), by its address in *_init.cpp's table. Before, a named
# function's sites counted as the previous sub_ function's, so a list keyed that way moved to other sites whenever the
# generator laid the files out differently (banjo-nx on the base: 19 of 298 sites not found).
ANY_FUNC = re.compile(r'^DEFINE_REX_FUNC\((\w+)\) \{$')
INIT_ENTRY = re.compile(r'^\s*\{ 0x([0-9A-F]{8}), (\w+) \},\s*$')


def function_addresses(gen):
    """name -> address (8 hex digits) of every function in the generated tree's *_init.cpp table."""
    names = {}
    for f in os.listdir(gen):
        if f.endswith('_init.cpp'):
            for line in open(os.path.join(gen, f), encoding='utf-8'):
                m = INIT_ENTRY.match(line)
                if m:
                    names.setdefault(m.group(2), m.group(1))
    return names


# ssasr-nx (2026-11-25): without the register diet (elide_lr_stores) the generator writes `ctx.lr = 0x...;` between
# the `// bctrl` comment and the call, and the r1 local adds ` REX_R1_ASSUMED();` after it: such sites were never
# tagged (0 sites in ssasr-nx's first trees, so the PC census named no call site). Both are accepted and kept.
SUFFIX = r'((?: REX_R1_ASSUMED\(\);)?)'
PLAIN = re.compile(r'^\tREX_CALL_INDIRECT_FUNC\(((?:ctx\.)?ctr\.u32)\);' + SUFFIX + '$')
SITE = re.compile(r'^\tREX_CALL_INDIRECT_FUNC_AT(?:_NC)?\(0x[0-9A-F]{8}, \d+, ((?:ctx\.)?ctr\.u32)\);' + SUFFIX + '$')
PROMOTED = re.compile(r'^\tif \(REX_PROMOTED_IS\(((?:ctx\.)?ctr\.u32), 0x[0-9A-F]{8}u\)\) \[\[likely\]\] \{ '
                      r'REX_PROMOTED_CALL\(.*\} else \{ REX_CALL_INDIRECT_FUNC_AT(?:_NC)?\(.*\); \}$')
# renut-ultimate (2026-12-09, game-code idea 63; docs/game-code-ideas.md): the tail calls through ctr (`bctr`: the call
# inside the block that saves and restores the registers around it, one tab deeper) tagged as the bctrl sites are, so
# the census, the one-entry site cache and promotions reach them too (Beautiful Katamari: 518 of them; its hottest
# function, sub_82288400, is one). Their site numbers start at 1000, apart from the bctrl sites' (which stay as they
# were, with the lists made from them). RENUT_INDIRECT_TAIL_SITES=0: left as they are, as before.
TAIL_SITES = os.environ.get('RENUT_INDIRECT_TAIL_SITES', '1') != '0'
TAIL_SITE_BASE = 1000
TAIL_ANY = re.compile(r'^(\t\t+)(?:REX_CALL_INDIRECT_FUNC|if \(REX_PROMOTED_IS\()')
TAIL_STATS = [0]
NO_CACHE_STATS = [0]  # game-code idea 72
MARKER = '// rexglue ports: indirect call sites (tools/indirect_calls.py)'
MACROS = MARKER + '''
#ifndef REX_PROMOTED_IS
#if defined(REX_PROMOTED_CALLS_OFF)
#define REX_PROMOTED_IS(x, target) false
#else
#define REX_PROMOTED_IS(x, target) ((uint32_t)(x) == (target))
#endif
#endif
// Batch 10, ideas 3603x / 3604x (tools/trusted_calls.py): how sure a promoted call's one target is: 1 the image, the function's own
// object; 2 the image; 3 the census alone. CMake RENUT_TRUSTED_CALLS=<level>: up to it the call is made without the look (NOT EXACT);
// not defined: the look, as ever. With RENUT_TRUSTED_CALLS_VERIFY the look is made: a call that would have gone wrong goes right and is named.
#ifndef REX_TRUSTED_CALL
#if !defined(RENUT_TRUSTED_CALLS) || defined(REX_PROMOTED_CALLS_OFF)
#define REX_TRUSTED_CALL(x, target, function, site, level) REX_PROMOTED_IS(x, target)
#elif defined(RENUT_TRUSTED_CALLS_VERIFY)
extern "C" __attribute__((cold, noinline)) bool RexTrustedMiss(unsigned function, unsigned site, unsigned target, unsigned went_to) noexcept;  // false
#define REX_TRUSTED_CALL(x, target, function, site, level) \
  (REX_PROMOTED_IS(x, target) || ((level) <= RENUT_TRUSTED_CALLS && RexTrustedMiss((function), (site), (target), (uint32_t)(x))))
#else
#define REX_TRUSTED_CALL(x, target, function, site, level) ((level) <= RENUT_TRUSTED_CALLS || REX_PROMOTED_IS(x, target))
#endif
#endif
#ifndef REX_CALL_INDIRECT_FUNC_AT
#if defined(__SWITCH__) && !defined(REX_SITE_CACHE_OFF)
// blur-nx (2026-11-17, CG-08 of docs/codegen-ideas-3.md): a one-entry cache per site. The dispatch table is 2 bytes per
// guest code byte (20 MB for Blur), so a virtual call's table load usually misses (0.4-0.5 % of all console samples,
// 1.6-3.3 % of the audio worker's). The site keeps its first target and function in one 64-bit word (~target in the
// high half, and an empty word never taken for target 0xFFFFFFFF; the function as a 32-bit offset from RexSiteAnchor),
// read and written whole, so it is never torn. An empty word is filled by RexSiteMiss (out of line, once per site); a
// full word for another target takes the plain lookup inline, as without the cache (batch 1's version replaced full
// words on 1 miss in 16 from an out-of-line miss path: its polymorphic sites paid a call and a counter read at every
// miss, ~0.5 % of the frame jobs' samples). Memory::SetFunction clears every word after a table write
// (sdk/src/system/xmemory.cpp: the section rex_site_cache, only when a word was filled since). The table path and the
// result are the table's: exact. REX_SITE_CACHE_OFF: the plain lookup.
extern "C" unsigned char g_rex_site_cache_dirty;
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_GLOBALS_VIA_GOT)  // game-code idea 18: no GOT load
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_site_cache_dirty;
#endif
#if defined(REX_INDIRECT_SHARED)
// Port 1041 (Street12-NX F1, spongebob-nx F2, 2026-12-25): one function for the whole program, on a page of its own, at the end of
// sdk/src/system/function_dispatcher.cpp. It was an inline function here: a game's other modules linked into the NRO have their
// hidden symbols made local (sdk/cmake/rexglue_switch.cmake), so each module had its own, while the words of rex_targets are shared:
// a word one module wrote sent another module's call to a wrong address.
extern "C" __attribute__((visibility("hidden"))) void RexSiteAnchor(PPCContext& ctx, uint8_t* base);
#else
[[gnu::noinline, gnu::used]] inline void RexSiteAnchor(PPCContext&, uint8_t*) {}
#endif
// (game-code idea 56: the range the template's REX_CALL_INDIRECT_FUNC checks; an older pch has the exact one)
#ifndef REX_DISPATCH_CHECK_SIZE
#define REX_DISPATCH_CHECK_SIZE (REX_CODE_SIZE + REX_THUNK_RESERVE_SIZE)
#endif
[[gnu::noinline]] inline void RexSiteMiss(uint64_t* slot, uint32_t t, PPCContext& ctx, uint8_t* base) {
  PPCFunc* f = nullptr;
  if ((uint32_t)(t - REX_CODE_BASE) < REX_DISPATCH_CHECK_SIZE) [[likely]] f = REX_LOOKUP_FUNC(base, t);
  if (f) [[likely]] {
    const intptr_t off = (intptr_t)f - (intptr_t)&RexSiteAnchor;
    if (off == (intptr_t)(int32_t)off && t != 0xFFFFFFFFu) {
      __atomic_store_n(slot, (uint64_t(~t) << 32) | uint32_t(int32_t(off)), __ATOMIC_RELAXED);
      if (!__atomic_load_n(&g_rex_site_cache_dirty, __ATOMIC_RELAXED))
        __atomic_store_n(&g_rex_site_cache_dirty, 1, __ATOMIC_RELAXED);
    }
  } else {
    ctx.last_indirect_target = t;
    f = rex::runtime::ResolveIndirectFunction(t);
  }
  f(ctx, base);
}
#if defined(REX_INDIRECT_SHARED)
// renut-ultimate (2026-12-14, game-code ideas 244 and 246; docs/game-code-ideas.md).
// 246: a site reads its word, and whatever is not in it is found by one shared function: one call through a pointer a site, where
// the three ways out (the word's function, the table's, the first time's) had a call and its registers each, about forty
// instructions at every place of a virtual call.
// 244: what the sites' words do not hold, and the sites without one (their targets change all the time), is looked up in 2,048
// words of the same kind (the function as an offset from RexSiteAnchor), by the target's address, in front of the dispatch table: the table keeps 8 bytes for each guest
// instruction, so each target's entry lies on a line and nearly always a page of its own, and its load waited for memory (0.5 %
// of the game threads' samples in Beautiful Katamari, half of it at two sites). In the same section as the sites' words:
// Memory::SetFunction clears them with those. The words are whole or not there: no lock.
extern "C" __attribute__((visibility("hidden"))) uint64_t rex_targets[2048];
[[gnu::always_inline]] static inline uint32_t rex_target_place_(uint32_t t) { return ((t >> 2) ^ (t >> 13)) & 2047u; }
[[gnu::always_inline]] static inline PPCFunc* rex_word_function_(uint64_t word) {
  return (PPCFunc*)((intptr_t)&RexSiteAnchor + (intptr_t)(int32_t)(uint32_t)word);
}
[[gnu::noinline]] inline PPCFunc* RexTargetFind(uint32_t t, PPCContext& ctx, uint8_t* base) {
  PPCFunc* f = nullptr;
  if ((uint32_t)(t - REX_CODE_BASE) < REX_DISPATCH_CHECK_SIZE) [[likely]] f = REX_LOOKUP_FUNC(base, t);
  if (!f) [[unlikely]] {
    ctx.last_indirect_target = t;
    return rex::runtime::ResolveIndirectFunction(t);
  }
  const intptr_t off = (intptr_t)f - (intptr_t)&RexSiteAnchor;
  if (off == (intptr_t)(int32_t)off && t != 0) {
    __atomic_store_n(&rex_targets[rex_target_place_(t)], (uint64_t(t) << 32) | uint32_t(int32_t(off)), __ATOMIC_RELAXED);
    if (!__atomic_load_n(&g_rex_site_cache_dirty, __ATOMIC_RELAXED))
      __atomic_store_n(&g_rex_site_cache_dirty, 1, __ATOMIC_RELAXED);
  }
  return f;
}
[[gnu::always_inline]] static inline PPCFunc* rex_target_function_(uint32_t t, PPCContext& ctx, uint8_t* base) {
  const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(t)], __ATOMIC_RELAXED);
  if ((word >> 32) == t) [[likely]] return rex_word_function_(word);
  return RexTargetFind(t, ctx, base);
}
// A site whose word is another target's, or still empty: filled once, as before.
[[gnu::noinline]] inline PPCFunc* RexSiteFind(uint64_t* slot, uint32_t t, PPCContext& ctx, uint8_t* base) {
  PPCFunc* const f = rex_target_function_(t, ctx, base);
  if (__atomic_load_n(slot, __ATOMIC_RELAXED) == 0) {
    const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(t)], __ATOMIC_RELAXED);
    if ((word >> 32) == t) __atomic_store_n(slot, word, __ATOMIC_RELAXED);
  }
  return f;
}
// The target stands plain in a word's high half (cmp x, x, lsr #32). An empty word reads as target 0's: a call of 0 then reaches
// RexSiteAnchor, which does what a call of nothing does.
#define REX_CALL_INDIRECT_FUNC_AT(function, site, x)                                                    \\
  do {                                                                                                  \\
    static uint64_t rex_site_cache_ __attribute__((section("rex_site_cache")));                         \\
    const uint32_t rex_site_t_ = (uint32_t)(x);                                                         \\
    const uint64_t rex_site_c_ = __atomic_load_n(&rex_site_cache_, __ATOMIC_RELAXED);                   \\
    PPCFunc* const rex_site_f_ = (rex_site_c_ >> 32) == rex_site_t_                                     \\
                                     ? rex_word_function_(rex_site_c_)                                  \\
                                     : RexSiteFind(&rex_site_cache_, rex_site_t_, ctx, base);           \\
    rex_site_f_(ctx, base);                                                                             \\
  } while (0)
#define REX_CALL_INDIRECT_FUNC_AT_NC(function, site, x)                                                 \\
  do {                                                                                                  \\
    const uint32_t rex_site_t_ = (uint32_t)(x);                                                         \\
    rex_target_function_(rex_site_t_, ctx, base)(ctx, base);                                            \\
  } while (0)
// 248: what a promoted site's guards let through (under a tenth of its calls) goes through one function: no word of its own.
[[gnu::noinline]] inline void RexCallTarget(PPCContext& ctx, uint8_t* base, uint32_t t) {
  rex_target_function_(t, ctx, base)(ctx, base);
}
#define REX_CALL_INDIRECT_FUNC_AT_COLD(function, site, x) RexCallTarget(ctx, base, (uint32_t)(x))
#else
#define REX_CALL_INDIRECT_FUNC_AT(function, site, x)                                                    \\
  do {                                                                                                  \\
    static uint64_t rex_site_cache_ __attribute__((section("rex_site_cache")));                         \\
    const uint32_t rex_site_t_ = (uint32_t)(x);                                                         \\
    const uint64_t rex_site_c_ = __atomic_load_n(&rex_site_cache_, __ATOMIC_RELAXED);                   \\
    if ((uint32_t)(rex_site_c_ >> 32) == ~rex_site_t_ && rex_site_c_ != 0) [[likely]]                  \\
      ((PPCFunc*)((intptr_t)&RexSiteAnchor + (intptr_t)(int32_t)(uint32_t)rex_site_c_))(ctx, base);     \\
    else if (rex_site_c_ != 0)                                                                          \\
      REX_CALL_INDIRECT_FUNC(rex_site_t_);                                                              \\
    else                                                                                                \\
      RexSiteMiss(&rex_site_cache_, rex_site_t_, ctx, base);                                            \\
  } while (0)
#define REX_CALL_INDIRECT_FUNC_AT_NC(function, site, x) REX_CALL_INDIRECT_FUNC(x)  // game-code idea 63: no cache
#endif  // REX_INDIRECT_SHARED
#define REX_PROMOTED_CALL(target, function) ((void)0)
#elif defined(__SWITCH__) || defined(REX_INDIRECT_CENSUS_OFF)
#define REX_CALL_INDIRECT_FUNC_AT(function, site, x) REX_CALL_INDIRECT_FUNC(x)
#define REX_PROMOTED_CALL(target, function) ((void)0)
#define REX_CALL_INDIRECT_FUNC_AT_NC(function, site, x) REX_CALL_INDIRECT_FUNC(x)
#else
extern "C" unsigned char g_rex_indirect_census;
extern "C" volatile unsigned long long g_rex_promoted_calls;
extern "C" void RexIndirectCensus(unsigned function, unsigned site, unsigned target) noexcept;
extern "C" void RexPromotedMismatch(unsigned target) noexcept;
#define REX_CALL_INDIRECT_FUNC_AT(function, site, x)                                              \\
  do {                                                                                            \\
    if (g_rex_indirect_census) [[unlikely]] RexIndirectCensus((function), (site), (uint32_t)(x)); \\
    REX_CALL_INDIRECT_FUNC(x);                                                                    \\
  } while (0)
#define REX_CALL_INDIRECT_FUNC_AT_NC(function, site, x) REX_CALL_INDIRECT_FUNC_AT(function, site, x)
#define REX_PROMOTED_CALL(target, function)                                    \\
  do {                                                                         \\
    g_rex_promoted_calls = g_rex_promoted_calls + 1;                           \\
    if (REX_LOOKUP_FUNC(base, target) != &function) [[unlikely]] RexPromotedMismatch(target); \\
  } while (0)
#endif
#endif
'''
DECL_BEGIN = '// rexglue ports: targets of promoted indirect calls (tools/indirect_calls.py)'
DECL_END = '// end of promoted targets'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True, help='generated folder (*_recomp.N.cpp and *_pch.h)')
    ap.add_argument('--promote', help='list of `<function> <site> <target>` lines (hex, decimal, hex)')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    files = sorted(f for f in os.listdir(a.gen) if re.match(r'\w+_recomp\.\d+\.cpp$', f))
    pchs = [f for f in os.listdir(a.gen) if f.endswith('_pch.h')]
    if not files or len(pchs) != 1:
        sys.exit('ERROR (post-codegen patch): indirect_calls: no *_recomp.N.cpp or no single *_pch.h in %s' % a.gen)
    promote = {}
    if a.promote and os.path.exists(a.promote):
        for line in open(a.promote, encoding='utf-8'):
            line = line.split('#')[0].split()
            if len(line) >= 3:
                promote[(line[0].upper(), int(line[1]))] = [t.upper() for t in line[2:5]]
    # renut-ultimate (2026-12-09, game-code idea 72): the polymorphic sites of a census (app/indirect_no_cache.txt, next
    # to the promotions; tools/indirect_no_cache.py) without the one-entry cache. RENUT_INDIRECT_NO_CACHE=0: none.
    no_cache = set()
    nc_path = os.path.join(os.path.dirname(a.promote) if a.promote else os.path.join(a.gen, '..'), 'indirect_no_cache.txt')
    if os.environ.get('RENUT_INDIRECT_NO_CACHE', '1') != '0' and os.path.exists(nc_path):
        for line in open(nc_path, encoding='utf-8'):
            line = line.split('#')[0].split()
            if len(line) >= 2:
                no_cache.add((line[0].upper(), int(line[1])))
    texts = {}
    defined = set()
    addresses = function_addresses(a.gen)
    for f in files:
        texts[f] = open(os.path.join(a.gen, f), encoding='utf-8').read().split('\n')
        for line in texts[f]:
            m = FUNC.match(line)
            if m:
                defined.add(m.group(2))
    tagged = promoted = chained = already = changed = 0
    used = set()
    for f in files:
        lines = texts[f]
        out = list(lines)
        function = None
        ordinal = 0
        tail_ordinal = TAIL_SITE_BASE
        bctr_at = None  # game-code idea 63: the line of the last `// bctr` (a tail call through ctr)
        targets = set()
        for i, line in enumerate(lines):
            m = ANY_FUNC.match(line)
            if m:
                name = m.group(1)
                function = name[4:] if FUNC.match(line) else addresses.get(name)
                ordinal = 0
                tail_ordinal = TAIL_SITE_BASE
                bctr_at = None
                continue
            if TAIL_SITES and line.rstrip() == '\t// bctr':
                bctr_at = i
                continue
            indent = '\t'
            if function is None or not (line.startswith('\tREX_CALL_INDIRECT_') or line.startswith('\tif (REX_PROMOTED_IS(')):
                # Game-code idea 63: the bctr tail call's call inside its block (the registers it saves and restores
                # around the call), within a few lines of its comment.
                tm = TAIL_ANY.match(line) if (TAIL_SITES and function is not None and bctr_at is not None and
                                              i - bctr_at <= 12) else None
                if not tm:
                    continue
                indent = tm.group(1)
                inner = '\t' + line[len(indent):]
                m = PLAIN.match(inner) or SITE.match(inner) or PROMOTED.match(inner)
                if not m:
                    continue
                bctr_at = None
                suffix = m.group(2) if m.re is not PROMOTED and m.lastindex and m.lastindex >= 2 else ''
                site = tail_ordinal
                tail_ordinal += 1
                TAIL_STATS[0] += 1
            else:
                # Only the plain `bctrl` form here: the generator's other indirect calls (the forms that save and
                # restore registers around the call) are left as they are and not counted.
                m = PLAIN.match(line) or SITE.match(line) or PROMOTED.match(line)
                prev = lines[i - 2] if i >= 2 and lines[i - 1].startswith('\tctx.lr = ') else (lines[i - 1] if i else '')
                if not m or i == 0 or not prev.startswith('\t// bctrl'):
                    continue
                suffix = m.group(2) if m.re is not PROMOTED and m.lastindex and m.lastindex >= 2 else ''
                site = ordinal
                ordinal += 1
            expr = m.group(1)
            # Game-code idea 63: a tail site (from 1000) without the one-entry cache until a census shows its target
            # (the hottest, sub_82288400's, dispatches on an object's state: the cache would pay its compare at every
            # call of another target). The census and promotions still reach it.
            # Game-code idea 72: and a polymorphic site of the census (app/indirect_no_cache.txt).
            at = ('REX_CALL_INDIRECT_FUNC_AT_NC' if site >= TAIL_SITE_BASE or (function, site) in no_cache
                  else 'REX_CALL_INDIRECT_FUNC_AT')
            if (function, site) in no_cache:
                NO_CACHE_STATS[0] += 1
            tag = '%s(0x%s, %d, %s);%s' % (at, function, site, expr, suffix)
            wanted = promote.get((function, site))
            if wanted:
                for target in wanted:
                    if target not in defined:
                        sys.exit('ERROR (post-codegen patch): indirect_calls: %s names target %s for %s site %d, '
                                 'which is not a function of %s' % (a.promote, target, function, site, a.gen))
                new = indent
                for n, target in enumerate(wanted):
                    new += ('if (REX_PROMOTED_IS(%s, 0x%su)) %s{ REX_PROMOTED_CALL(0x%s, sub_%s); sub_%s(ctx, base); } '
                            'else ' % (expr, target, '[[likely]] ' if n == 0 else '', target, target, target))
                new += '{ %s }' % tag
                targets.update(wanted)
                promoted += 1
                chained += len(wanted) > 1
                used.add((function, site))
                # An earlier run (and tools/direct_calls.py after it) may have written the same line with __imp__.
                if line.replace('__imp__sub_', 'sub_') == new:
                    already += 1
                    continue
            else:
                new = indent + tag
                if line == new:
                    already += 1
                    continue
            tagged += 1
            out[i] = new
        # The file's own header declares only what the generator saw it call.
        if DECL_BEGIN in out:
            b, e = out.index(DECL_BEGIN), out.index(DECL_END)
            del out[b:e + 1]
        if targets:
            first = next(k for k, l in enumerate(out) if l.startswith('#include'))
            out[first + 1:first + 1] = [DECL_BEGIN] + ['DECLARE_REX_FUNC(sub_%s);' % t for t in sorted(targets)] + \
                [DECL_END]
        if out != lines:
            changed += 1
            if not a.check:
                open(os.path.join(a.gen, f), 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
    missing = [k for k in promote if k not in used]
    if missing:
        sys.exit('ERROR (post-codegen patch): indirect_calls: %d sites of %s are not in the generated code (first: %s '
                 'site %d): make the list again from a census of this code' %
                 (len(missing), a.promote, missing[0][0], missing[0][1]))
    pch = os.path.join(a.gen, pchs[0])
    text = open(pch, encoding='utf-8').read()
    if MARKER not in text:
        anchor = '//=============================================================================\n// Flush Mode'
        if anchor not in text:
            sys.exit('ERROR (post-codegen patch): indirect_calls: no "Flush Mode" section in %s: the generated pch '
                     'changed' % pch)
        if not a.check:
            open(pch, 'w', encoding='utf-8', newline='\n').write(text.replace(anchor, MACROS + '\n' + anchor, 1))
    elif MACROS not in text:
        # renut-ultimate (2026-11-17, port 150): an older form of the block (before CG-08's site caches, say) is put in
        # place of, as loop_locals.py does with its own: a game's tree gets the current macros without a new codegen.
        # The block ends with REX_CALL_INDIRECT_FUNC_AT's two #endif lines, every form of it so far.
        start = text.index(MARKER)
        tail = '#endif\n#endif\n'
        end = text.index(tail, text.index('#ifndef REX_CALL_INDIRECT_FUNC_AT', start)) + len(tail)
        if not a.check:
            open(pch, 'w', encoding='utf-8', newline='\n').write(text[:start] + MACROS + text[end:])
        print('indirect_calls: the macros in %s were replaced by the current ones' % pch)
    print('indirect_calls%s: %d bctrl sites written (%d promoted to a guarded direct call, %d of them with two or '
          'three targets; %d in the list), %d already as wanted; %d files changed' %
          (' (check only)' if a.check else '', tagged, promoted, chained, len(promote), already, changed))
    print('indirect_calls: %d polymorphic sites without the one-entry cache (game-code idea 72)' % NO_CACHE_STATS[0])
    if TAIL_STATS[0]:
        print('indirect_calls: %d of them tail calls through ctr (bctr), sites from %d (game-code idea 63)' %
              (TAIL_STATS[0], TAIL_SITE_BASE))


if __name__ == '__main__':
    main()
