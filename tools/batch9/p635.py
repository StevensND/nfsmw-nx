"""tools/codegen_batch9.py: i635 (agent P, 2026-12-27); HOT comes from the runner."""
import os
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
def i635_site_word_from_its_own_page(root):
    """a site's word holds its function as an offset from RexSiteAnchor's page: `adrp w; add; ldr; cmp; b.ne; adrp anchor; add x, x, word, asr 32; blr`. The offset counts from the page the word itself
    lies on: the first adrp made it already, the second goes. (The word is read by one ldr with :lo12:, idea 560's gain is in it.) Exact: the same function is called; a word is written by RexSiteFind
    alone, whole, with its own page's offset, and only if that fits 32 bits. An empty word must fail the test: today it is 0 and stands for a call of address 0 (RexSiteAnchor); here it is 0xFFFFFFFE, no
    address of an instruction. The one place that empties the words (Memory::SetFunction, sdk/src/system/xmemory.cpp) has to write that value too: it reads it from rex_site_empty_word, a weak constant that
    the pch gives (none there: 0, as before). An SDK without that line: nothing is changed."""
    p = root + '/app/generated/renut_pch.h'; s = open(p, encoding='utf-8').read(); n = 0
    x = root + '/sdk/src/system/xmemory.cpp'
    if os.path.isfile(x) and 'rex_site_empty_word' not in open(x, encoding='utf-8').read(): print('i635_site_word_from_its_own_page: 0 places (the SDK empties the words with 0)'); return
    i = s.find('#define REX_CALL_INDIRECT_FUNC_AT('); j = s.find('#endif', i); k = s.find('[[gnu::noinline]] inline PPCFunc* RexSiteFind(')
    j = s.find('} while (0)', i)
    if i < 0 or k < 0 or k > i: print('i635_site_word_from_its_own_page: 0 places'); return
    a = s.index('  if (__atomic_load_n(slot, __ATOMIC_RELAXED) == 0) {', k); b = s.index('  return f;', a)
    find = '''  if ((uint32_t)__atomic_load_n(slot, __ATOMIC_RELAXED) == REX_SITE_EMPTY) {  // (batch 9, idea 635: from the word's own page)
    const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(t)], __ATOMIC_RELAXED);
    const intptr_t off = (intptr_t)f - ((intptr_t)slot & ~(intptr_t)0xFFF);
    if ((uint32_t)word == t && off == (intptr_t)(int32_t)off) __atomic_store_n(slot, (uint64_t(uint32_t(int32_t(off))) << 32) | t, __ATOMIC_RELAXED);
  }
'''
    macro = '''#define REX_CALL_INDIRECT_FUNC_AT(function, site, x)                                                    \\
  do {                                                                                                  \\
    static uint64_t rex_site_cache_ __attribute__((section("rex_site_cache"))) = REX_SITE_EMPTY;        \\
    const uint32_t rex_site_t_ = (uint32_t)(x);                                                         \\
    intptr_t rex_site_p_; uint64_t rex_site_c_;                                                         \\
    __asm__ __volatile__("adrp %0, %2\\n\\tldr %1, [%0, #:lo12:%2]" : "=&r"(rex_site_p_), "=r"(rex_site_c_) : "S"(&rex_site_cache_)); \\
    PPCFunc* const rex_site_f_ = (uint32_t)rex_site_c_ == rex_site_t_                                     \\
                                     ? (PPCFunc*)(rex_site_p_ + ((int64_t)rex_site_c_ >> 32))            \\
                                     : RexSiteFind(&rex_site_cache_, rex_site_t_, ctx, base);           \\
    rex_site_f_(ctx, base);                                                                             \\
  '''
    s = s[:k] + '#define REX_SITE_EMPTY 0xFFFFFFFEull\nextern "C" { __attribute__((used, visibility("hidden"))) inline const uint64_t rex_site_empty_word = REX_SITE_EMPTY; }  // (xmemory.cpp empties the words with it)\n' + s[k:a] + find + s[b:i] + macro + s[j:]
    wr(p, s); n = 1
    print('i635_site_word_from_its_own_page: %d places' % n)


def _keep_reset_guard(rule):
    """tools/reset_guard.py skips every round but the last of a loop it knows by its text (console, 27 December 2026: the main thread -1.94 %), more than any rule here saves: a copy whose loop a rule makes
    unknown to it is given back as it was."""
    import functools, glob, os, sys

    def loops(s, rg):
        n = 0; L = s.replace('\r', '').split('\n')
        for i, l in enumerate(L):
            if l != rg.HEAD: continue
            j = next((k for k in range(i, len(L)) if L[k] == '\t}' and 'goto loc_' in L[k - 1]), None)
            if j is None: continue
            try: rg.plan(L, i, j + 1); n += 1
            except rg.No: pass
        return n

    @functools.wraps(rule)
    def run(root):
        rg = None
        if os.environ.get('RENUT_RESET_GUARD') != '0':
            sys.path.insert(0, os.environ.get('RENUT_TOOLS') or os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
            try: import reset_guard as rg
            except ImportError: pass
            finally: sys.path.pop(0)
        old = {}
        for p in HOT(root) if rg else ():
            with open(p, encoding='utf-8', newline='') as f: s = f.read()
            if rg.HEAD in s and loops(s, rg): old[p] = s
        rule(root)
        for p, s in old.items():
            with open(p, encoding='utf-8', newline='') as f: t = f.read()
            if t != s and loops(t, rg) < loops(s, rg):
                with open(p, 'w', encoding='utf-8', newline='') as f: f.write(s)
                print('%s: %s left as it was (the reset guard\'s loop)' % (rule.__name__, os.path.basename(p)))
    return run


i635_site_word_from_its_own_page = _keep_reset_guard(i635_site_word_from_its_own_page)

