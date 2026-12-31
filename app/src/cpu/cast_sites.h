// Port 1863 (2026-12-28, game-code idea 3830): a C++ dynamic_cast in the game's code remembers what the last one said (tools/cast_sites.py puts
// it at the calls).
//
// The compiler's library answers a dynamic_cast by walking the class's list of bases and comparing type names letter by letter: about 270
// instructions, thousands of times a frame in a game that asks "is it a ...?" before it uses an object. The answer hangs on the object's class
// alone, that is on the word an object of a class with virtual functions begins with (the address of its table), and on what the call says about
// the two types, which are constants of the place in the code. So each place keeps one 64-bit word: the table's address of the object it met
// last, and the step from the pointer to the answer. An object of the same class gets the same step; any other goes the whole way as before.
//
// What is kept is only what cannot change (Learn, cast_sites.cpp): the class's data lie in the image's read-only part, the object is not one
// under construction, the class has no virtual bases (there the step stands in the object). Everything else is asked every time.
//
// Not the same behind it: the registers a call may spoil, and the dead words below the stack pointer. No code of the console's compiler reads them.
#pragma once
#include <cstdint>

namespace renut::cast_sites {

inline constexpr uint32_t kNull = 0x80000000u;    // the step's word for "it is none": a null pointer
inline constexpr uint64_t kNone = 1ull << 32;     // nothing learned: no class's table lies at address 1

// Behind a call that went the whole way: 'p' was asked, 'r' is the answer (all 64 bits of r3). 'first', 'last': the image's read-only part.
[[gnu::cold, gnu::noinline]] void Learn(const uint8_t *base, uint64_t *site, uint32_t p, uint64_t r, uint32_t first, uint32_t last);
// An in-run A/B's half (target 1027): off forgets every place and learns nothing.
void Apply(bool on);

}  // namespace renut::cast_sites

// The call '...' (the statements the line had there), or the answer of last time. One load and one store of a whole word: a thread sees a pair
// another one kept or the pair before it.
#define REX_CAST_SITE(first, last, ...)                                                                                              \
  do {                                                                                                                               \
    static uint64_t rex_cast_site_ = ::renut::cast_sites::kNone;                                                                      \
    const uint64_t rex_cast_p_ = ctx.r3.u64, rex_cast_k_ = __atomic_load_n(&rex_cast_site_, __ATOMIC_RELAXED);                        \
    if (__builtin_expect(uint32_t(rex_cast_p_) != 0, 1) && __builtin_expect(REX_LOAD_U32(uint32_t(rex_cast_p_)) == uint32_t(rex_cast_k_ >> 32), 1)) { \
      ctx.r3.u64 = uint32_t(rex_cast_k_) == ::renut::cast_sites::kNull ? 0u : rex_cast_p_ + int64_t(int32_t(uint32_t(rex_cast_k_))); \
    } else {                                                                                                                         \
      __VA_ARGS__                                                                                                                    \
      ::renut::cast_sites::Learn(base, &rex_cast_site_, uint32_t(rex_cast_p_), ctx.r3.u64, first, last);                              \
    }                                                                                                                                \
  } while (0)
