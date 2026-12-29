// tabletennis-nx (2026-12-29): the ends of the buffers whose streams wait for their whole copy (render/draw.cpp, renut_whole_dynamic_buffers), those
// noted lately, as four words a draw compares at once. In a game that rewrites a buffer every frame some end is always live: the test is
// asked of every draw's streams.
#pragma once

#include <cstdint>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace renut::gpu::dynamic_ends {

inline constexpr uint32_t kEnds = 4;
inline constexpr uint32_t kNone = 1;  // (no fetch constant ends there: an end is a multiple of four)

// The words hold for the frame they were made in, until the next note (Forget).
struct alignas(16) Live {
  uint32_t end[kEnds] = {kNone, kNone, kNone, kNone};
  uint64_t frame = UINT64_MAX;
  void Forget() { frame = UINT64_MAX; }
};

// A vertex fetch constant's end: its address (word 0, the type bits off) plus its size (word 1's, in bytes).
[[gnu::always_inline]] inline uint32_t FetchEnd(uint32_t w0, uint32_t w1) { return (w0 & ~3u) + (w1 & 0x3FFFFFCu); }

// 'end_at(i)': the i-th end noted, 0 for none; 'live(i)': whether it was noted lately.
template <class EndAt, class IsLive>
inline void MakeLive(Live &l, uint64_t frame, EndAt &&end_at, IsLive &&live) {
  for (uint32_t i = 0; i < kEnds; ++i)
    l.end[i] = end_at(i) && live(i) ? end_at(i) : kNone;
  l.frame = frame;
}

// Whether one of the draw's streams ends at a live end. 'words': each stream's fetch constant in its first two words.
template <uint32_t kStreams>
[[gnu::always_inline]] inline bool Gated(const Live &l, const uint32_t (&words)[kStreams][4], uint32_t n) {
#if defined(__aarch64__)
  const uint32x4_t live = vld1q_u32(l.end);
  uint32x4_t hit = vdupq_n_u32(0);
  for (uint32_t i = 0; i < n; ++i)
    hit = vorrq_u32(hit, vceqq_u32(live, vdupq_n_u32(FetchEnd(words[i][0], words[i][1]))));
  return vmaxvq_u32(hit) != 0;
#else
  bool hit = false;
  for (uint32_t i = 0; i < n; ++i)
    for (const uint32_t e : l.end)
      hit |= e == FetchEnd(words[i][0], words[i][1]);
  return hit;
#endif
}

}  // namespace renut::gpu::dynamic_ends
