// The small-block allocator's lists (app/src/blur_small_alloc.cpp, #220), apart from it so that tools/tests/small_lists_test.cpp can
// run them on the PC: which class a size has, a thread's lists, and the global ones they are filled from and handed back to.
//
// Port 1588 (memory round 3, 2026-12-27): the global lists hold whole chains, so that neither exchange walks one. A hand-back followed 65
// links to find where to cut, and a refill up to 128 under the global lock: blocks nobody had touched for a frame or more, each a trip to
// memory (console, Katamari's hub, HC14: ~5 us a frame of the render thread, which frees what the game's draw thread allocates, and ~4 us of
// that one). A thread has two chains of a class now: the one new and delete work on, and a full one set aside. A list that is full becomes
// the one aside, and the one that was there goes to the global list as it is, by one word in its first block; a refill takes two chains.
// (Port 1483 had moved chains too, but had to find their last block.)
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

namespace blur::small_alloc {

constexpr uint32_t kClasses = 10;
constexpr uint32_t kSize[kClasses] = {16, 32, 48, 64, 96, 128, 192, 256, 384, 512};
constexpr size_t kMaxSmall = 512;
constexpr uint32_t kBatch = 128;      // blocks moved between a thread and the global lists at a time
                                      // (ssasr-nx 2026-11-27, batch 5 H84: 32 before; a quarter of the global lock's takes)
constexpr uint32_t kKeep = 64;        // a list with more free blocks than this is set aside whole (128, half of it handed back, before port 1588)
constexpr size_t kPiece = 64 * 1024;  // the arena is carved in pieces of this size, one class each

// The class of a size, less one (0 to 511): the leading bit's place (5 at the least: 16, 32, 48 and 64 are steps of 16) and the bit behind it, as the
// sizes are a power of two and one and a half times it. No branch to guess: the sizes come mixed.
[[gnu::always_inline]] constexpr uint32_t ClassOf(size_t less_one) {
  const uint32_t m = uint32_t(less_one), top = uint32_t(__builtin_clz(m | 32)) ^ 31;
  return 2 * top + (2 * m >> top) - 10;
}

struct Node {
  Node* next;      // the chain's last block: null
  uint64_t chain;  // the first block of a chain in a global list: the next chain's first block, and above it this chain's length
};
static_assert(sizeof(Node) <= kSize[0]);
constexpr uint32_t kFew = 16;           // a chain shorter than this (a thread that ended left it) is not worth the lock alone
constexpr uint32_t kLengthShift = 48;  // (no address of the Switch's or the PC's is longer)
// A thread's free blocks of one class: both words in one line, read and written together.
struct List {
  Node* free = nullptr;
  uint64_t count = 0;
};

struct Global {
  std::mutex mutex;
  Node* free[kClasses] = {};         // each a stack of chains
  uint8_t* carve = nullptr;          // the next uncarved piece
  uint8_t* end = nullptr;            // the arena's end
  uint8_t* begin = nullptr;
  uint8_t* cursor[kClasses] = {};    // the current piece of each class: its next block and its end
  uint8_t* limit[kClasses] = {};
  uint64_t exhausted = 0;
};

// A chain (not empty) onto the global list, and one off it (empty: there is none). The caller holds the global lock.
inline void PushChain(Global& g, uint32_t c, const List& l) {
  l.free->chain = uint64_t(reinterpret_cast<uintptr_t>(g.free[c])) | l.count << kLengthShift;
  g.free[c] = l.free;
}
inline List PopChain(Global& g, uint32_t c) {
  Node* const first = g.free[c];
  if (!first) return {};
  g.free[c] = reinterpret_cast<Node*>(uintptr_t(first->chain & ((uint64_t(1) << kLengthShift) - 1)));
  return {first, first->chain >> kLengthShift};
}
// Up to `want` blocks never used before (fewer: the arena is used up). piece_class: by the piece's number, written before any of its blocks is
// handed out (a thread that deletes a block got it through the program's own synchronisation with the one that allocated it).
inline List Carve(Global& g, uint8_t* piece_class, uint32_t c, uint32_t want) {
  List l;
  const uint32_t size = kSize[c];
  for (; l.count < want; ++l.count) {
    uint8_t* at = g.cursor[c];
    if (!at || at + size > g.limit[c]) {
      if (!g.carve || g.carve + kPiece > g.end) {
        ++g.exhausted;
        break;
      }
      at = g.carve;
      piece_class[size_t(at - g.begin) / kPiece] = uint8_t(c);
      g.limit[c] = at + kPiece;
      g.carve += kPiece;
    }
    g.cursor[c] = at + size;
    Node* const n = reinterpret_cast<Node*>(at);
    n->next = l.free;
    l.free = n;
  }
  return l;
}
// Blocks of class c into the thread's two lists, which are both empty; the caller holds the global lock. Short chains are joined (fewer than
// kFew links are followed for one), but never to a long one: no chain is longer than a list set aside, or these joined.
inline void Refill(Global& g, uint8_t* piece_class, List& l, List& aside, uint32_t c) {
  l = PopChain(g, c);
  if (l.free) {
    aside = PopChain(g, c);
    while (l.count < kFew && aside.free && aside.count <= kKeep / 2) {
      Node* last = l.free;
      while (last->next) last = last->next;
      last->next = aside.free;
      l.count += aside.count;
      aside = PopChain(g, c);
    }
    return;
  }
  l = Carve(g, piece_class, c, kBatch / 2);
  if (l.count == kBatch / 2) aside = Carve(g, piece_class, c, kBatch / 2);
}

// Port 1486 (2026-12-27): a thread's lists with its first use and its end. A count of kNotYet says "this thread has not said that it
// has blocks of this class": that is more than any limit and comes with an empty list, so the allocator meets it on its two
// slow ways alone (a list is empty; a count is above kKeep) and what runs at every new and delete stays as it was. There the thread
// arrives (its end is asked for: the allocator's EndOfThread), and at its end every list goes back to the global ones. What is
// allocated and freed after that (another destructor of the same thread) is taken and given back at once.
constexpr uint64_t kNotYet = uint64_t(1) << 63;
struct ThreadLists {
  List of[kClasses];
  List aside[kClasses];  // a full chain, or nothing: used when the list above is empty, handed back when it is full again
  bool ended = false;
  constexpr ThreadLists() {
    for (List& l : of) l.count = kNotYet;
  }
};

inline void GiveAll(Global& g, ThreadLists& t, uint32_t c) {
  List &l = t.of[c], &aside = t.aside[c];
  if (l.free || aside.free) {
    std::lock_guard lock(g.mutex);
    if (l.free) PushChain(g, c, l);
    if (aside.free) PushChain(g, c, aside);
  }
  l = {nullptr, kNotYet};
  aside = {};
}

// new, when the thread's list of class c is empty: a block, or null (the arena is used up). arrive(): the thread's first time.
template <class Arrive>
inline Node* TakeSlow(Global& g, uint8_t* piece_class, ThreadLists& t, uint32_t c, Arrive&& arrive) {
  List& l = t.of[c];
  if (l.count & kNotYet) {
    l.count = 0;
    if (!t.ended) arrive();
  }
  if (List& aside = t.aside[c]; !l.free) {
    if (aside.free) {
      l = aside;
      aside = {};
    } else {
      std::lock_guard lock(g.mutex);
      Refill(g, piece_class, l, aside, c);
    }
  }
  Node* const n = l.free;
  if (n) {
    l.free = n->next;
    --l.count;
  }
  if (t.ended) [[unlikely]] GiveAll(g, t, c);
  return n;
}

// delete, when the count (the block put on the list is in it) is above kKeep.
template <class Arrive>
inline void PutSlow(Global& g, ThreadLists& t, uint32_t c, Arrive&& arrive) {
  List& l = t.of[c];
  if (l.count & kNotYet) {
    l.count &= ~kNotYet;
    if (t.ended) GiveAll(g, t, c);
    else arrive();
    return;
  }
  List& aside = t.aside[c];
  if (aside.free) {
    std::lock_guard lock(g.mutex);
    PushChain(g, c, aside);
  }
  aside = l;
  l = {};
}

inline void EndOfThread(Global& g, ThreadLists& t) {
  t.ended = true;
  for (uint32_t c = 0; c < kClasses; ++c)
    if (!(t.of[c].count & kNotYet)) GiveAll(g, t, c);
}

}  // namespace blur::small_alloc
