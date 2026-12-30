"""Port 1551 (tools/codegen_batch9.py): i5601 (the pch only)."""
import re
def rd(p): return open(p, encoding='utf-8', newline='').read()
def wr(p, t): open(p, 'w', encoding='utf-8', newline='').write(t)
PLACE = ('[[gnu::always_inline]] static inline uint32_t rex_target_place_(uint32_t t) { return ((t >> 2) ^ (t >> 13)) & 2047u; }',
         '[[gnu::always_inline]] static inline uint32_t rex_target_place_(uint32_t t) { return ((t >> 3) ^ (t >> 13)) & 2047u; }  // port 1551\n'
         '// The same word by its distance in bytes, one shift less: ((t >> 3 ^ t >> 13) & 2047) * 8. (volatile: one load of the whole word, as the atomic one, whose\n'
         '// address GCC wants in one register.)\n'
         '[[gnu::always_inline]] static inline uint64_t rex_target_word_(uint32_t t) {\n'
         '  return *(const volatile uint64_t*)((const char*)rex_targets + (size_t)((t ^ (t >> 10)) & (2047u * 8u)));\n}')
LOOK = 'const uint64_t word = __atomic_load_n(&rex_targets[rex_target_place_(t)], __ATOMIC_RELAXED);'
SITE = re.compile(r'(\[\[gnu::noinline(?:, gnu::cold)?\]\] inline PPCFunc\* )RexSiteFind(\(uint64_t\* slot, uint32_t t, PPCContext& ctx, uint8_t\* base\) \{\n)(.*?\n\}\n)', re.S)
# is the site's word filled? (i635, in front of this rule, has another empty word than 0: asked against 0, a site whose target another site had looked up was never filled)
EMPTY = {False: '__atomic_load_n(slot, __ATOMIC_RELAXED) != 0', True: '(uint32_t)__atomic_load_n(slot, __ATOMIC_RELAXED) != REX_SITE_EMPTY'}
def i5601_target_look_is_shorter(root):
    """RexCallTarget (every call through a pointer that no site word holds) and RexSiteFind: the word's place in rex_targets is (t >> 3 ^ t >> 13) & 2047, taken as
    a distance in bytes: 11 instructions for 13, 3 cycles less in front of the load. (Nine of ten functions start at a multiple of 8: the shift by 3 loses nothing,
    random sets of 100 to 600 targets clash as often as before.) RexSiteFind looks a filled site's target up without a frame; filling an empty one is a function
    of its own. Exact: a word names its target and is believed only for it; a word of another target, or an empty one, goes the slow way as before."""
    p = root + '/app/generated/renut_pch.h'; s = rd(p); nl = '\r\n' if '\r\n' in s[:4000] else '\n'; t = s.replace('\r\n', '\n'); n = 0
    if t.count(PLACE[0]) == 1 and '  if ((uint32_t)word == t) [[likely]] return rex_word_function_(word)' in t and 'uint64_t rex_targets[2048];' in t.split(PLACE[0])[0]:
        t = t.replace(PLACE[0], PLACE[1]); n = t.count(LOOK); t = t.replace(LOOK, 'const uint64_t word = rex_target_word_(t);')
        m = SITE.search(t)
        if m:
            t = t[:m.start()] + m[1] + 'RexSiteFill' + m[2] + m[3] + m[1] + 'RexSiteFind' + m[2] + \
                '  if (%s) [[likely]] {\n    const uint64_t word = rex_target_word_(t);\n' % EMPTY[bool(re.search(r'(?m)^#define REX_SITE_EMPTY ', t))] + \
                '    if ((uint32_t)word == t) [[likely]] return rex_word_function_(word);\n  }\n  return RexSiteFill(slot, t, ctx, base);\n}\n' + t[m.end():]
            n += 1
        wr(p, t.replace('\n', nl))
    print('i5601_target_look_is_shorter: %d places' % n)
