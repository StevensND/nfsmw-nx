// renut-ultimate (2026-12-13, game-code batch 3, idea 173): the cache-miss census (CMake RENUT_MISS_CENSUS, a PC census build).
// Every guest load and store of the generated code goes through a model of the Switch's caches (the Cortex-A57's 32 KB
// two-way L1 data cache a thread, the shared 2 MB sixteen-way L2), counted per source line: which guest instructions miss,
// and which misses a stride prefetcher already covers. And where each missing address came from: the last pointers a
// thread loaded are kept, and a miss at pointer + offset (0 to 4,095) is charged to the load that fetched the pointer, with
// its offset and how many accesses earlier the pointer was loaded. That is what a prefetch needs: which load's next value
// to look ahead at, and which lines behind it. miss_census.cpp writes logs/miss_census.txt; tools/miss_report.py reads it.
//
// A miss is not counted as one but by the time the thread would stand still for it, in misses' worth: the model has the
// processor's window (a load's result may be late for about 36 accesses before everything waits), its six line fill buffers
// and the lines on their way, so misses that overlap cost what the first one costs, and one behind a pointer that is itself
// late costs the whole chain. With RENUT_MISS_CENSUS_PREFETCH the rules of tools/prefetch_ahead.py go through it too: what
// is left is what the rules do not reach, and a prefetch that finds the buffers full waits as it does on the Switch.
//
// A trace: while logs/miss_trace.go exists, every access goes into logs/miss_trace_<N>.bin (and the file is removed once
// enough are in): 12 bytes each, the address, the value a 32-bit load got, the site, the kind and the thread; the sites'
// lines in logs/miss_trace_sites.txt. tools/miss_replay.cpp runs it through the same timing with any set of rules.
//
// Included at the end of the generated pch (tools/miss_census.py), after every step that defines an access macro. Run it
// with the copies off (banjo_cpu_enhancements = false), so every access is the generated code's own.
#pragma once
#if defined(RENUT_MISS_CENSUS)
#include <cstdint>

#include <simde/x86/sse4.1.h>

#include "cpu/miss_model.h"

struct RexMissSite;
// One access that misses behind a pointer: the byte offset (exact: the objects need not lie on 64-byte lines, so a line's
// start counted from the pointer is another line for another object) and the line of code that makes it.
struct RexMissLine {
  uint16_t off = 0xFFFF;
  const RexMissSite* by = nullptr;
  uint64_t misses = 0, lead = 0;  // misses: cycles waited; lead: accesses between the pointer's load and this one, by the cycles
};
struct RexMissSite {
  const char* file;
  uint32_t line;
  bool store = false;          // a store: the store buffer hides its misses, but a load that follows onto the line waits
  uint32_t registered = 0, id = 0, trace = 0;  // trace: its number in a trace, from 1
  uint64_t n = 0, l1 = 0, l2 = 0;
  uint64_t stall = 0;          // cycles the thread stood still for this line's accesses
  uint64_t silent = 0;         // a store: how often the memory already held the value (logs/miss_silent.txt, idea 215)
  renut::miss::Stride stride;
  // as a load of pointers
  uint32_t last_ea = 0;
  int32_t step = 0;            // the last distance between two loads here, in bytes
  int32_t usual = 0;           // the usual one, by majority vote (the last may be the jump to another array)
  uint32_t usual_votes = 0;
  uint64_t regular = 0;        // loads whose distance was the one before
  uint32_t last_when = 0, gaps = 0;
  uint64_t gap = 0;            // accesses from one load here to the next, summed over `gaps` of them
  uint32_t last_value = 0;
  int32_t value_step = 0;      // the last distance between two pointers loaded here (objects allocated side by side)
  uint32_t value_old = 0;      // a distance seen before it, kept: what most of them were
  uint64_t value_regular = 0;  // pointers at that usual distance
  uint32_t link = 0;           // a list: this load's address was `link` bytes into what it loaded last time
  uint64_t chained = 0;        // how often, with the same link
  // Where this pointer itself lies: `parent_off` bytes into the target of another site's pointer (by majority, sampled).
  const RexMissSite* parent = nullptr;
  uint32_t parent_off = 0, parent_votes = 0, parent_tries = 0, parent_hits = 0;
  uint64_t behind = 0;         // cycles waited behind the pointers this line loaded
  RexMissLine lines[32];
  RexMissSite* next = nullptr;
};
void RexMissHit(RexMissSite& site, uint32_t ea);
void RexMissLoaded(RexMissSite& site, uint32_t ea, uint32_t value);

// The access counted, and where it lies from base (with REX_PHYS_HOST_OFFSET, as the pch's own macros: without it the
// stores through the 0xE0000000 view land a page off on Windows, which the first census run's torn title picture showed).
extern thread_local RexMissSite* rex_miss_last;  // the last site that went through the model
#define REX_MISS_STORE_(T, SWAP, ea, y) ({ static RexMissSite rex_ms_{__FILE__, __LINE__, true}; const T rex_mv_ = (T)SWAP(y); \
                                           const u32 rex_mea_ = (u32)(ea); RexMissHit(rex_ms_, rex_mea_); \
                                           REX_GUEST_VOLATILE T* const rex_mp_ = (REX_GUEST_VOLATILE T*)(base + rex_mea_ + REX_PHYS_HOST_OFFSET(rex_mea_)); \
                                           rex_ms_.silent += *rex_mp_ == rex_mv_; *rex_mp_ = rex_mv_; })
// A vector store takes its address through REX_RAW_ADDR like a vector load: the store itself tells which it was.
[[gnu::always_inline]] static inline void rex_miss_store_v_(const uint8_t* base, simde__m128i* p, simde__m128i v) {
  if ((size_t)((const uint8_t*)p - base) < 0x100002000ull) rex_miss_last->store = true;
  if (rex_miss_last->store && simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(*p, v)) == 0xFFFF) ++rex_miss_last->silent;
  simde_mm_store_si128(p, v);
}
#define REX_MISS_(ea) ({ static RexMissSite rex_ms_{__FILE__, __LINE__}; const u32 rex_mea_ = (u32)(ea); \
                         RexMissHit(rex_ms_, rex_mea_); (size_t)rex_mea_ + REX_PHYS_HOST_OFFSET(rex_mea_); })
#undef REX_LOAD_U8
#undef REX_LOAD_U16
#undef REX_LOAD_U32
#undef REX_LOAD_U64
#define REX_LOAD_U8(x) (*(REX_GUEST_VOLATILE u8*)(base + REX_MISS_(x)))
#define REX_LOAD_U16(x) __builtin_bswap16(*(REX_GUEST_VOLATILE u16*)(base + REX_MISS_(x)))
#define REX_LOAD_U32(x) ({ static RexMissSite rex_ms_{__FILE__, __LINE__}; const u32 rex_mea_ = (u32)(x); \
                           RexMissHit(rex_ms_, rex_mea_); \
                           const u32 rex_mv_ = __builtin_bswap32(*(REX_GUEST_VOLATILE u32*)(base + rex_mea_ + REX_PHYS_HOST_OFFSET(rex_mea_))); \
                           RexMissLoaded(rex_ms_, rex_mea_, rex_mv_); rex_mv_; })
#define REX_LOAD_U64(x) __builtin_bswap64(*(REX_GUEST_VOLATILE u64*)(base + REX_MISS_(x)))
#undef REX_LOAD_D_U8
#undef REX_LOAD_D_U16
#undef REX_LOAD_D_U32
#undef REX_LOAD_D_U64
#define REX_LOAD_D_U8(r, d) REX_LOAD_U8((u32)(r) + (d))
#define REX_LOAD_D_U16(r, d) REX_LOAD_U16((u32)(r) + (d))
#define REX_LOAD_D_U32(r, d) REX_LOAD_U32((u32)(r) + (d))
#define REX_LOAD_D_U64(r, d) REX_LOAD_U64((u32)(r) + (d))
#undef REX_LOAD_D_U64_R
#undef REX_LOAD_D_U32_R
#define REX_LOAD_D_U64_R(r, d) REX_LOAD_D_U64(r, d)
#define REX_LOAD_D_U32_R(r, d) REX_LOAD_D_U32(r, d)
#undef REX_STORE_U8
#undef REX_STORE_U16
#undef REX_STORE_U32
#undef REX_STORE_U64
#define REX_STORE_U8(x, y) REX_MISS_STORE_(u8, , x, y)
#define REX_STORE_U16(x, y) REX_MISS_STORE_(u16, __builtin_bswap16, x, y)
#define REX_STORE_U32(x, y) REX_MISS_STORE_(u32, __builtin_bswap32, x, y)
#define REX_STORE_U64(x, y) REX_MISS_STORE_(u64, __builtin_bswap64, x, y)
#undef REX_STORE_D_U8
#undef REX_STORE_D_U16
#undef REX_STORE_D_U32
#undef REX_STORE_D_U64
#define REX_STORE_D_U8(r, d, y) REX_STORE_U8((u32)(r) + (d), y)
#define REX_STORE_D_U16(r, d, y) REX_STORE_U16((u32)(r) + (d), y)
#define REX_STORE_D_U32(r, d, y) REX_STORE_U32((u32)(r) + (d), y)
#define REX_STORE_D_U64(r, d, y) REX_STORE_U64((u32)(r) + (d), y)
// Vector accesses, dcbz and the atomics.
#undef REX_RAW_ADDR
#define REX_RAW_ADDR(x) (base + REX_MISS_(x))
// The game's own prefetches (dcbt, dcbtst): the 128 bytes of the 360's line, both halves; nothing waits for them.
void RexMissPrefetch(uint32_t ea);
#undef REX_PREFETCH
void RexMissDcbt(RexMissSite& site, uint32_t ea);
#define REX_PREFETCH(x, write) ({ static RexMissSite rex_ms_{__FILE__, __LINE__}; RexMissDcbt(rex_ms_, (u32)(x) & ~127u); })
#define simde_mm_store_si128(p, v) rex_miss_store_v_(base, (simde__m128i*)(p), (v))
#endif
