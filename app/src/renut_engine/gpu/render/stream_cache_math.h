/**
 * @file    gpu/render/stream_cache_math.h
 * @brief   Ports 514-515, 520 and 536 (sasrt-nx's 2026-12-03 hand-off): the kick copies' range lookup and notes, and
 *          the stream cache's room and overlap rules, apart from draw.cpp so tools/tests/stream_cache_math_test.cpp
 *          can check them.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

namespace renut::gpu {

// Port 514 (sasrt_renut_kick_stream_copies): one range of a kick's copies, by guest physical address; 'offset' is where
// its bytes start in the copies' data.
struct KickRange {
  uint32_t physical = 0, size = 0;
  size_t offset = 0;
};

// The offset in the copies' data of [physical, physical + bytes) when one range holds all of it, SIZE_MAX otherwise.
// 'ranges' sorted by physical address, not overlapping (SasrtTakeKickCopies builds them so).
inline size_t KickRangeOffset(const KickRange *ranges, size_t n, uint32_t physical, size_t bytes) {
  if (!ranges || !n)
    return SIZE_MAX;
  // The last range starting at or below 'physical' (upper_bound, then one back).
  size_t lo = 0, hi = n;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (ranges[mid].physical <= physical)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == 0)
    return SIZE_MAX;
  const KickRange &r = ranges[lo - 1];
  const uint32_t into = physical - r.physical;
  if (into > r.size || bytes > size_t(r.size - into))
    return SIZE_MAX;
  return r.offset + into;
}

// Port 515 (sasrt_stream_cache_evict): what an eviction pass brings the cache down to: an eighth under the cap, or,
// when the cache is already at or under that (a big copy refused), an eighth of the cap below where it is (0 at least).
inline uint64_t EvictTargetBytes(uint64_t cache_bytes, uint64_t cap) {
  const uint64_t eighth = cap / 8;
  const uint64_t under_cap = cap - eighth;
  if (cache_bytes > under_cap)
    return under_cap;
  return cache_bytes > eighth ? cache_bytes - eighth : 0;
}

// Port 515 (sasrt_whole_no_overlap): whether [a_lo, a_hi) covers at least half of [lo, hi) (any overlap when the range
// is a byte long; none when they do not meet or either range is empty).
inline bool CoversHalf(uintptr_t lo, uintptr_t hi, uintptr_t a_lo, uintptr_t a_hi) {
  if (hi <= lo || a_hi <= a_lo)
    return false;
  const uintptr_t a = a_lo > lo ? a_lo : lo, b = a_hi < hi ? a_hi : hi;
  if (b <= a)
    return false;
  return uint64_t(b - a) >= uint64_t(hi - lo) / 2;
}

// Port 520 (sasrt-nx's 2026-12-03 patch 6): a stream refused for overlapping at 'refused_frame' (UINT64_MAX: never) is
// refused again, before its pages are scanned, until 'window' frames have passed. A frame count below the refusal's (a
// reset) ends it.
inline bool RefusedRecently(uint64_t refused_frame, uint64_t frame, uint64_t window) {
  return refused_frame != UINT64_MAX && frame >= refused_frame && frame - refused_frame < window;
}

// pgr4-nx (2026-12-07, renut_whole_written_backoff): the frames a whole stream found written at 'streak' checks in a row
// (on different frames) waits before its pages are read again: none below 'min_streak'; then 'first', doubling at each
// further refusal, at most 'max'. 0: no wait (or 'first' or 'max' 0).
inline uint64_t WrittenBackoffFrames(uint32_t streak, uint32_t min_streak, uint64_t first, uint64_t max) {
  if (streak < min_streak || first == 0 || max == 0)
    return 0;
  uint64_t frames = first;
  for (uint32_t i = min_streak; i < streak && frames < max; ++i)
    frames *= 2;
  return frames < max ? frames : max;
}

// Port 520, correcting port 515's sasrt_whole_no_overlap: whether a whole copy of 'bytes' is checked against the live
// whole copies (and refused when it mostly overlaps one): at 'min_bytes' or more; at any size when it would take the
// cache past 'cap'; and at any size once the cache holds 'pct' percent of the cap, but only while the cache is evicting
// for room: an eviction pass ('evict_last_frame', 0: none yet) within 'pressure_frames' frames. pressure_frames < 0: the
// share rule at all times (port 515's, which refused Ocean View's copies with its cache at 80-96 % of the cap and no
// eviction); 0: never.
inline bool OverlapCheckWanted(uint64_t bytes, uint64_t min_bytes, uint64_t cache_bytes, uint64_t cap, uint64_t pct,
                               uint64_t frame, uint64_t evict_last_frame, int64_t pressure_frames) {
  if (bytes >= min_bytes || cache_bytes + bytes > cap)
    return true;
  const bool evicting = pressure_frames < 0 || (evict_last_frame != 0 && frame >= evict_last_frame &&
                                                frame - evict_last_frame < uint64_t(pressure_frames));
  return evicting && cache_bytes * 100 >= cap * pct;
}

// Port 520 (sasrt_renut_kick_stream_copies): appends each entry of 'found' that is neither among the list's last
// 'lookback' entries (as the list was at the call) nor earlier in 'found' itself. Consecutive draws bind the same
// buffers; the take merges whatever is noted, so a stream left out here is one already there.
template <typename List, typename T>
inline void AppendUnseen(List &list, const T *found, size_t n, size_t lookback) {
  if (!found)
    return;
  const size_t tail = list.size() > lookback ? list.size() - lookback : 0;
  for (size_t i = 0; i < n; ++i) {
    bool seen = false;
    for (size_t j = tail; j < list.size() && !seen; ++j)
      seen = list[j] == found[i];
    if (!seen)
      list.push_back(found[i]);
  }
}

// Port 536 (sasrt-nx's patch 7, sasrt_renut_kick_fetch_notes): the range a vertex fetch constant's buffer gives the kick
// copies' notes. 'index' is the fetch constant (64-95), w0 and w1 its two words as the device holds them. Below the
// streams' first constant ('first_stream', d3d::kFirstVertexFetchIndex: 78) only a vertex fetch constant counts (type 3
// in w0's low bits), not a texture's words. The range starts 'lead' bytes before the buffer (a fetch-data copy reads them
// too: port 406's renut_fetch_lead_bytes) when the buffer starts at 'lead' or above. False, and 'out' untouched: no
// address, no size, or an address past guest physical memory's 512 MB.
inline bool KickFetchRange(uint32_t index, uint32_t first_stream, uint32_t w0, uint32_t w1, uint32_t lead,
                           std::pair<uint32_t, uint32_t> &out) {
  if (index < first_stream && (w0 & 3u) != 3u)
    return false;
  uint32_t va = w0 & ~3u, size = w1 & 0x3FFFFFCu;  // size: w1's 24-bit word count, in bytes
  if (!va || !size || va >= 0x20000000u)
    return false;
  if (va >= lead) {
    va -= lead;
    size += lead;
  }
  out = {va, size};
  return true;
}

// Port 536 (sasrt-nx's patch 7, sasrt_renut_kick_recording_notes): a recording's ranges for its runs: AppendUnseen's
// rule, and never more than 'cap' entries in all (a runaway recording's later draws are left out: they read guest memory
// at the kick, as before the recordings were noted). False once the cap is reached with entries to add (repeats or not).
template <typename List, typename T>
inline bool AppendUnseenCapped(List &list, const T *found, size_t n, size_t lookback, size_t cap) {
  if (list.size() >= cap)
    return !found || n == 0;
  AppendUnseen(list, found, n, lookback);
  if (list.size() <= cap)
    return true;
  list.resize(cap);
  return false;
}

}  // namespace renut::gpu

// Port 541 (wwe2k14-nx v1.0.1, its 0906b13f; hardened): the rules of renut_stream_volatile_skip and
// renut_handover_min_texels, apart from draw.cpp so tools/tests/stream_cache_math_test.cpp can check them.
namespace renut::gpu {

// A vertex stream the game rewrites (a guest buffer it fills again before each draw) is converted at every flush, and
// TrackConvertedStream hashed its whole range after each conversion for a copy that never came (WWE 2K14: 22-48 streams
// a frame, almost none ever promoted). A stream whose bytes changed at kVolatileChanges conversions in a row is hashed
// again only at every kVolatileProbe-th conversion; a probe that finds the bytes held puts it back on the normal path.
constexpr uint32_t kVolatileChanges = 8, kVolatileProbe = 16;

// Whether this conversion's hash is skipped: 'changes' is the run of conversions whose bytes had changed, 'seen' the
// conversions counted before this one (0 on the first). With the rule off, never.
inline bool VolatileStreamSkip(bool on, uint32_t changes, uint32_t seen) {
  return on && changes >= kVolatileChanges && seen % kVolatileProbe != 0;
}

// The run after a hashed conversion: 0 when the bytes held, one more (saturating at 255) when they changed. The first
// conversion of an entry has nothing to hold against and counts as a change.
inline uint32_t VolatileChangesAfter(uint32_t changes, bool held) {
  return held ? 0u : (changes < 255u ? changes + 1u : changes);
}

// Port 541 (renut_handover_min_texels): whether a colour hand-over may take a destination of width x height texels.
// 'min_texels' <= 0: any size (the rule off); otherwise at least that many texels (the 64-bit product cannot overflow).
inline bool HandOverSizeEnough(uint32_t width, uint32_t height, int64_t min_texels) {
  return min_texels <= 0 || uint64_t(width) * uint64_t(height) >= uint64_t(min_texels);
}

// Port 1611, second part (host code round 2, 2026-12-27): a mesh object's hit marks its whole copies' records used at its first proof of
// a block of so many frames, not of each frame (draw.cpp WholeGeometryLocked): two to four lines of memory elsewhere, written
// for every mesh a frame draws. So a whole copy's mark may be that much older than its last draw, and the passes that drop
// copies by their idle time take it off: a copy still drawn is never idle, and one that is not goes at most a block later than before.
constexpr uint64_t kWholeMarkFrames = 8;
constexpr uint64_t WholeIdleFrames(uint64_t frame, uint64_t last_used, bool whole) {
  const uint64_t idle = frame - last_used;
  return !whole ? idle : idle > kWholeMarkFrames ? idle - kWholeMarkFrames : 0;
}

// Port 1886 (idea 9220, 2026-12-28; draw.cpp StreamCacheWalkLocked): the two passes over every entry of the stream and index caches, at the end
// of every 60th frame, looked at some 1,900 nodes each in a level, spread over the heap: a millisecond on one frame a second, to
// let go of copies that nothing has drawn for 20 s. With room to spare ('plenty') and hardly more entries than the last pass left they come every
// 240th. A copy goes up to 180 frames later: memory alone.
constexpr uint64_t kCacheWalkFrames = 60, kCacheWalkPlenty = 240;
constexpr size_t kCacheWalkMore = 512;
constexpr bool CacheWalkDue(uint64_t frame, bool plenty, size_t entries, size_t left) {
  return frame % kCacheWalkFrames == 0 && (!plenty || frame % kCacheWalkPlenty == 0 || entries > left + kCacheWalkMore);
}

}  // namespace renut::gpu
