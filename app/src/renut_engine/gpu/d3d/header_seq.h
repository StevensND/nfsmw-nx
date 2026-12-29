/**
 * @file    gpu/d3d/header_seq.h
 * @brief   The guest headers a kind of Direct3D call reads, a frame's list of them, and the last frame's as the guess of what
 *          comes next: the drawing device's setters (renut_header_prefetch_ahead, A/B 598; d3d_native_state.cpp has the
 *          story) and the reference counts (renut_refcount_prefetch_ahead, A/B 701; hooks/resource.cpp). Hints only.
 *
 * Port 1403 and 1405 (host code round, 2026-12-27): out of those two files, with the usual step (the call is where the last frame's
 * list says) apart from the search. Nothing but the standard library, so tools/tests/header_seq_test.cpp checks it on the PC.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace renut::gpu::native {

// A list's two arrays. Port 1409: an object of their own, all zeros, so in .bss: beside the list's two pointers they were
// 128 KB of zeros in the program file for each list. Their list is made of them at compile time (constinit).
struct HeaderWords {
  static constexpr uint32_t kMax = 16384;  // a frame's noted calls (~11,000 of the setters' on pgr4-nx's line)
  static constexpr uint32_t kPad = 16;     // the zeros after a list's end: no header is at 0, so no call "follows" there
  static_assert(kMax % 16 == 0);
  alignas(64) uint32_t a[kMax + kPad];
  uint32_t b[kMax + kPad];
};

// 'Switches' has at least bool-like 'prefetch', 'two' and 'stay'; it shares the first line with the places. 'Shared': several
// threads may call: each word is read and written whole (a call lost to a race only makes a guess miss), and whatever the
// threads do, both places stay within the arrays: 'write' moves by one from a value that is not a list's end (looked at
// whenever it stands at the start of a line, and the end does), and 'read' moves past an entry that is not 0, or stays
// (a full list's end is a 0 nobody writes over).
//
// Port 1643 (speed round, 2026-12-27): the places are pointers to the next entry (they were two counts beside two arrays'
// addresses: 26 instructions a step, now 12), and a call the last frame's list does not have is passed by: 'read' STAYS.
// It went on by one, so four new calls in a row (one more mesh than the frame before) moved it past the entries that
// followed, the search looked four entries back at most, and the rest of the frame was lost: in a level more than a third of the
// setters' calls had no guess and searched for one in vain. Now the search looks at the next sixteen entries (things that
// went), and every eighth lost call's search at the next sixty-four. (tools/tests/header_seq_test.cpp counts both on
// frames that change.) A/B 1141: the place moves on and the search is the old one.
//
// Port 1725 (speed round, 2026-12-27): a jump is believed when the next call follows it. A new call's header often stands a little
// further on too (textures many meshes share). The search found it there, and the calls that really followed then lay behind the
// place, where it never looks. Now the place before a jump is kept, and the next call that does not follow looks from there again.
// The usual step is as it was. The setters' list only ('stay' 2; A/B 1144): on made-up frames in six shapes it searched a tenth to
// a third less there, but the reference counts' searched more when their calls come slot by slot.
// Port 1726: those have what they really lacked, which of the two calls it was: Release notes its header's address and one (headers
// lie on whole words, and the line asked for is the same). Without it a new mesh's calls put the place where the list has the
// Releases of what is counted up now, a mesh too far, and it stayed there for the rest of the frame: on frames of which 2 to 6 %
// changes a third to a half of the calls searched, with it a twentieth to an eighth. (tools/tests/header_seq_test.cpp)
template <class Switches, bool Shared>
struct alignas(64) HeaderList {
  static constexpr uint32_t kMax = HeaderWords::kMax, kPad = HeaderWords::kPad;
  static constexpr uint32_t kLost = 8, kFar = 4;  // every eighth lost call's search looks four times as far
  uint32_t *read;        // the last frame's list, at the call that is due (a 0: its end)
  uint32_t *write;       // this frame's, at the next free entry
  uint32_t *held;        // the place while the short way is closed (Short); never null, whoever reads it when
  uint32_t *cur;         // where this frame's list begins
  uint32_t *words;       // both arrays: a, b
  uint32_t lost = 0;     // calls the last frame's list did not have since a search last found one
  uint32_t closed = 0;   // Short(false)
  Switches is;
  uint32_t jumped = 0;   // port 1725: the place a search last went to (its index in 'words' and one more; 0: none)
  uint32_t back = 0;     // and the one it left for it (an index). Only a call that searches reads the two.
  constexpr explicit HeaderList(HeaderWords &w) : read(w.b), write(w.a), held(w.b), cur(w.a), words(w.a) {}  // ('w': zeros)

  template <class T>
  [[gnu::always_inline]] static T Get(const T &v) {
    if constexpr (!Shared)
      return v;
#if defined(__SWITCH__)
    return *const_cast<const volatile T *>(&v);  // (a relaxed atomic load, in one instruction; GCC makes two of it)
#else
    return std::atomic_ref<T>(const_cast<T &>(v)).load(std::memory_order_relaxed);
#endif
  }
  template <class T>
  [[gnu::always_inline]] static void Set(T &v, T x) {
    if constexpr (!Shared)
      v = x;
    else
#if defined(__SWITCH__)
      *const_cast<volatile T *>(&v) = x;  // (a relaxed store: as the load)
#else
      std::atomic_ref<T>(v).store(x, std::memory_order_relaxed);
#endif
  }
  // The two places at once (they are side by side: one load, one store).
  struct Places {
    uint32_t *read, *write;
  };
  [[gnu::always_inline]] Places Both() const {
#if defined(__SWITCH__)
    if constexpr (Shared) {  // (one ldp: each half is read whole; GCC makes no pair of volatile loads)
      Places p;
      asm("ldp %0, %1, %2" : "=r"(p.read), "=r"(p.write) : "Ump"(*reinterpret_cast<const Places *>(&read)));
      return p;
    }
#endif
    return {Get(read), Get(write)};
  }
  [[gnu::always_inline]] void SetBoth(uint32_t *new_read, uint32_t *new_write) {
#if defined(__SWITCH__)
    if constexpr (Shared) {
      asm("stp %1, %2, %0" : "=Ump"(*reinterpret_cast<Places *>(&read)) : "r"(new_read), "r"(new_write));
      return;
    }
#endif
    Set(read, new_read);
    Set(write, new_write);
  }
  // Array b, and whether 'q' is the end of a full list.
  static constexpr uint32_t kList = kMax + kPad;
  [[gnu::always_inline]] bool Full(const uint32_t *q) const {
    const ptrdiff_t at = q - words;
    return at == ptrdiff_t(kMax) || at == ptrdiff_t(kList + kMax);
  }

  // The call written down at 'q' (the place in this frame's list) and both places set. At the start of a line (sixteen
  // entries) this list's next one and the last frame's are asked for, the latter's far enough on from 'due' that a line's
  // worth of calls is still to come before it, wherever in its line 'due' is.
  [[gnu::always_inline]] void Add(uint32_t va, uint32_t *q, uint32_t *due, uint32_t *new_read) {
    if ((reinterpret_cast<uintptr_t>(q) & 63) == 0) [[unlikely]] {
      if (Full(q)) {
        Set(read, new_read);
        return;
      }
      __builtin_prefetch(q + 16, 1);
      __builtin_prefetch(due + 31);
    }
    Set(*q, va);
    SetBoth(new_read, q + 1);
  }
  // The usual step: the header at 'va' (not 0) is the one that is due. It is written down, and '*ahead' is the header to ask
  // for now, the call after the next one's (0 at the list's end); the next one's was asked for a call ago. False, and
  // nothing done, when another one is due (or the short way is closed).
  [[gnu::always_inline]] bool Step(uint32_t va, uint32_t *ahead) {
    const Places at = Both();
    if (Get(*at.read) != va) [[unlikely]]
      return false;
    *ahead = Get(at.read[2]);
    Add(va, at.write, at.read, at.read + 1);
    return true;
  }
  // Any call: looks for it further on when another one is due. The headers of the next two calls (0: none).
  struct Ahead {
    uint32_t next = 0, next2 = 0;
  };
  Ahead Note(uint32_t va) {
    if (!va)  // (nothing is read at 0: not a header, and not in the lists)
      return {};
    uint32_t *&place = Place();
    uint32_t *due = Get(place);
    Add(va, Get(write), due, Get(read));
    if (is.prefetch <= 0)
      return {};
    if (Get(*due) != va) {
      uint32_t *found;
      if (is.stay > 1) {  // port 1725
        // (Nothing followed the jump: from the place before it. Whatever other threads did to the two words, each is an index of a
        // place in the arrays, and Further may start at any.)
        uint32_t *const from = Get(jumped) == uint32_t(due - words) + 1 ? words + Get(back) : due;
        found = Further(from, va);
        if (found && found != from) {
          Set(back, uint32_t(from - words));
          Set(jumped, uint32_t(found - words) + 2);
        } else {
          Set(jumped, 0u);
          if (!found)
            Set(place, from);
        }
      } else {
        found = is.stay > 0 ? Further(due, va) : Near(due, va);
      }
      if (!found)
        return {};  // lost here: no guess this time
      due = found;
      Set(lost, 0u);
    }
    Set(place, due + 1);
    return {Get(due[1]), is.two > 0 ? Get(due[2]) : 0};
  }
  // Where 'va' comes next from 'due' on, or null. Sixteen entries at a time (an end has sixteen zeros behind it, so they can
  // all be read), and no further than one that holds a list's end.
  [[gnu::noinline]] uint32_t *Further(uint32_t *due, uint32_t va) {
    const uint32_t before = Get(lost);
    Set(lost, before + 1);
    for (uint32_t left = (before + 1) % kLost ? 1 : kFar; left; --left, due += 16) {
      uint32_t end = 0;
#if defined(__aarch64__)
      // (Read whole, not atomically: a torn entry would only be another wrong guess, and a word is never torn.)
      const uint32x4x4_t e = vld1q_u32_x4(due);
      const uint32x4_t key = vdupq_n_u32(va);
      const auto mask = [&](uint32x4_t k) {
        const uint16x8_t lo = vcombine_u16(vmovn_u32(vceqq_u32(e.val[0], k)), vmovn_u32(vceqq_u32(e.val[1], k)));
        const uint16x8_t hi = vcombine_u16(vmovn_u32(vceqq_u32(e.val[2], k)), vmovn_u32(vceqq_u32(e.val[3], k)));
        return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(vcombine_u8(vmovn_u16(lo), vmovn_u16(hi))), 4)), 0);
      };
      if (const uint64_t is_va = mask(key))
        return due + (__builtin_ctzll(is_va) >> 2);
      end = left > 1 && mask(vdupq_n_u32(0)) != 0;
#else
      for (uint32_t k = 0; k < 16; ++k) {
        const uint32_t one = Get(due[k]);
        if (one == va)
          return due + k;
        end |= one == 0;
      }
#endif
      if (end)
        break;
    }
    return nullptr;
  }
  // A/B 1141's off half: twelve entries on and four back, and past the place when it is not there.
  [[gnu::cold, gnu::noinline]] uint32_t *Near(uint32_t *due, uint32_t va) {
    uint32_t *const first = due - words >= ptrdiff_t(kList) ? words + kList : words;
    for (uint32_t *at = due - first > 4 ? due - 4 : first; at < due + 12; ++at) {
      if (Get(*at) == va)
        return at;
    }
    if (Get(*due))
      Set(Place(), due + 1);
    return nullptr;
  }
  // Whether Step may be taken at all: closed, 'read' stands at a word that is always 0, and Note keeps the place in 'held'.
  void Short(bool open) {
    if (open == !Get(closed))
      return;
    if (open)
      Set(read, Get(held));
    else
      Set(held, Get(read));
    Set(closed, uint32_t(!open));
    if (!open)
      Set(read, words + kMax);
  }
  uint32_t *&Place() { return Get(closed) ? held : read; }
  // The Swap: this frame's list is the last one's now.
  void Frame() {
    uint32_t *const end = Get(write), *const list = Get(cur);
    uint32_t *const other = list == words ? words + kList : words;
    for (uint32_t k = 0; k < kPad; ++k)
      Set(end[k], uint32_t(0));
    Set(Place(), list);
    Set(cur, other);
    Set(write, other);
    Set(lost, 0u);
    Set(jumped, 0u);
  }
};

// The setters' (d3d_native_state.cpp's g_header_seq), with their other switches: each -1 until RefreshSetterLatches.
struct SetterSwitches {
  int8_t prefetch = -1;       // renut_header_prefetch_ahead, less A/B 598's off half
  int8_t stream_prev = -1;    // renut_stream_prev_prefetch, less A/B 595's (SetStreamSource)
  int8_t texture_batch = -1;  // renut_set_texture_batch, less A/B 607's (SetTexture)
  int8_t h72 = -1;            // ssasr_renut_host50 H72 (SetTexture)
  int8_t two = 0;             // renut-ultimate (2026-12-18): renut_header_prefetch_two, less A/B 719's off half
  int8_t stay = 2;            // port 1643: 0 in A/B 1141's off half; port 1725: 2, and 1 in A/B 1144's
  uint8_t frames = 0;         // port 1648: Swaps since they were read, and the A/B number they were read under
  int32_t read_ab = -1;
};
using HeaderSeq = HeaderList<SetterSwitches, false>;
static_assert(offsetof(HeaderSeq, is) + sizeof(SetterSwitches) <= 64, "a step reads one line of its own");

}  // namespace renut::gpu::native
