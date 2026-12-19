// LSFG GPU round (2026-12-17): the chain's dispatches in waves.
//
// lsfg_present.cpp records the chain's 100 dispatches in the graph's order and puts a wait (a barrier that completes
// every compute job before it) in front of each one that touches an image an earlier one of the same stretch touched.
// The graph lists its work one pyramid level after another, so nearly every dispatch reads what the one before it
// wrote: 84 waits a generated frame at x2, each on a job of a few thousand texels.
//
// Here the same dispatches are sorted into waves by what they depend on: a dispatch goes into the first wave after
// every earlier dispatch (in the graph's order) that wrote an image it reads, read an image it writes, or wrote an image
// it writes. Dispatches of one wave share no written image and read nothing the wave writes, so they may run side by
// side; one wait stands between two waves. Every dispatch still sees exactly the texels it saw in the graph's order
// (each of the three orderings above is kept), so the images are the same; only the number of waits changes (41 for
// either chain, whatever the number of generated frames).
//
// No deko3d here: tools/tests/lsfg_order_test.cpp builds it on the PC with lsfg-deko3d's own graph and checks every
// phase of both chains.
#pragma once

#include <lsfg/common/image_graph.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace renut::gpu::lsfg_order {

struct Step {
  uint32_t dispatch = 0;    // the graph's dispatch
  bool wait = false;        // it opens a wave: a wait before it
  bool invalidate = false;  // that wait also drops the texture cache: the wave samples an image written since the last drop
};

struct Access {
  const uint32_t *reads = nullptr, *writes = nullptr;
  uint32_t read_count = 0, write_count = 0;
};

// The images a dispatch samples and stores at this phase; false when the graph's tables do not hold it.
inline bool AccessOf(const ::lsfg::graph::Graph &g, uint32_t dispatch, uint32_t phase, Access &out) {
  if (dispatch >= g.dispatches.size())
    return false;
  const auto &entry = g.dispatches[dispatch];
  if (entry.variant_count == 0)
    return false;
  const uint64_t v = uint64_t(entry.variant_first) + (phase % entry.variant_count);
  if (v >= g.variants.size())
    return false;
  const auto &variant = g.variants[size_t(v)];
  const uint64_t count = uint64_t(variant.texture_count) + variant.storage_count;
  if (uint64_t(variant.binding_first) + count > g.bindings.size())
    return false;
  const uint32_t *b = g.bindings.data() + variant.binding_first;
  for (uint64_t i = 0; i < count; ++i)
    if (b[i] >= g.images.size())
      return false;
  out.reads = b;
  out.read_count = variant.texture_count;
  out.writes = b + variant.texture_count;
  out.write_count = variant.storage_count;
  return true;
}

// The phase's dispatches in waves. false (and out empty) when the graph cannot be read: the caller keeps the graph's
// own order.
inline bool Waves(const ::lsfg::graph::Graph &g, uint32_t phase, std::vector<Step> &out) {
  out.clear();
  const uint32_t n = uint32_t(g.dispatches.size());
  if (n == 0)
    return false;
  constexpr int32_t kNone = -1;
  std::vector<int32_t> last_write(g.images.size(), kNone), last_read(g.images.size(), kNone);
  std::vector<int32_t> wave(n, 0);
  for (uint32_t d = 0; d < n; ++d) {
    Access a;
    if (!AccessOf(g, d, phase, a))
      return false;
    int32_t w = 0;
    for (uint32_t i = 0; i < a.read_count; ++i)
      w = std::max(w, last_write[a.reads[i]] + 1);  // it reads what an earlier one wrote
    for (uint32_t i = 0; i < a.write_count; ++i) {
      w = std::max(w, last_write[a.writes[i]] + 1);  // it writes what an earlier one wrote
      w = std::max(w, last_read[a.writes[i]] + 1);   // it writes what an earlier one read
    }
    wave[d] = w;
    for (uint32_t i = 0; i < a.read_count; ++i)
      last_read[a.reads[i]] = std::max(last_read[a.reads[i]], w);
    for (uint32_t i = 0; i < a.write_count; ++i)
      last_write[a.writes[i]] = std::max(last_write[a.writes[i]], w);
  }
  std::vector<uint32_t> order(n);
  for (uint32_t d = 0; d < n; ++d)
    order[d] = d;
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return wave[a] < wave[b]; });
  // The texture cache: dropped at a wave's wait when the wave samples an image stored into since the last drop (the
  // frame begins with one).
  std::vector<uint8_t> dirty(g.images.size(), 0);
  out.reserve(n);
  for (uint32_t at = 0; at < n;) {
    uint32_t end = at;
    while (end < n && wave[order[end]] == wave[order[at]])
      ++end;
    bool invalidate = false;
    for (uint32_t i = at; i < end; ++i) {
      Access a;
      (void)AccessOf(g, order[i], phase, a);
      for (uint32_t r = 0; r < a.read_count; ++r)
        invalidate = invalidate || dirty[a.reads[r]] != 0;
    }
    if (invalidate)
      std::fill(dirty.begin(), dirty.end(), uint8_t(0));
    for (uint32_t i = at; i < end; ++i) {
      Access a;
      (void)AccessOf(g, order[i], phase, a);
      for (uint32_t s = 0; s < a.write_count; ++s)
        dirty[a.writes[s]] = 1;
      out.push_back(Step{order[i], i == at && at != 0, i == at && at != 0 && invalidate});
    }
    // A first wave that samples an image stored into is impossible (nothing was stored yet): invalidate is false there.
    at = end;
  }
  return true;
}

// The graph's own order with lsfg_present.cpp's rule for its waits, as steps (the form the chain had before; what the
// log's "waits" figure is compared with).
inline bool GraphOrder(const ::lsfg::graph::Graph &g, uint32_t phase, std::vector<Step> &out) {
  out.clear();
  const uint32_t n = uint32_t(g.dispatches.size());
  if (n == 0)
    return false;
  constexpr uint8_t kRead = 1, kWritten = 2;
  std::vector<uint8_t> hazards(g.images.size(), 0);
  out.reserve(n);
  for (uint32_t d = 0; d < n; ++d) {
    Access a;
    if (!AccessOf(g, d, phase, a)) {
      out.clear();
      return false;
    }
    bool wait = false, invalidate = false;
    for (uint32_t i = 0; i < a.read_count; ++i)
      if (hazards[a.reads[i]] & kWritten)
        wait = invalidate = true;
    for (uint32_t i = 0; i < a.write_count; ++i)
      if (hazards[a.writes[i]] != 0)
        wait = true;
    if (wait)
      std::fill(hazards.begin(), hazards.end(), uint8_t(0));
    for (uint32_t i = 0; i < a.read_count; ++i)
      hazards[a.reads[i]] |= kRead;
    for (uint32_t i = 0; i < a.write_count; ++i)
      hazards[a.writes[i]] |= kWritten;
    out.push_back(Step{d, wait, invalidate});
  }
  return true;
}

inline uint32_t Waits(const std::vector<Step> &steps) {
  uint32_t waits = 0;
  for (const Step &s : steps)
    waits += s.wait;
  return waits;
}

// Whether 'steps' gives every dispatch the texels the graph's order gives it. Each image carries the dispatch that
// stored into it last; a dispatch's inputs are those marks. True when the steps hold every dispatch once, no two
// dispatches between two waits touch an image one of them stores into, a sampled image stored into since the last
// texture cache drop gets a drop first, and every dispatch's inputs and every image's last writer are the graph
// order's. check_cache false leaves the texture cache rule out (the graph order's own waits are looser there).
inline bool SameResult(const ::lsfg::graph::Graph &g, uint32_t phase, const std::vector<Step> &steps,
                       bool check_cache = true) {
  const uint32_t n = uint32_t(g.dispatches.size());
  if (steps.size() != n || n == 0)
    return false;
  constexpr uint32_t kBefore = 0xFFFFFFFFu;  // the image's contents from before this frame
  // The graph's order: what each dispatch reads.
  std::vector<uint32_t> writer(g.images.size(), kBefore);
  std::vector<std::vector<uint32_t>> want(n);
  for (uint32_t d = 0; d < n; ++d) {
    Access a;
    if (!AccessOf(g, d, phase, a))
      return false;
    for (uint32_t i = 0; i < a.read_count; ++i)
      want[d].push_back(writer[a.reads[i]]);
    for (uint32_t i = 0; i < a.write_count; ++i)
      writer[a.writes[i]] = d;
  }
  const std::vector<uint32_t> want_final = writer;
  // The steps.
  std::fill(writer.begin(), writer.end(), kBefore);
  std::vector<uint8_t> seen(n, 0), read_now(g.images.size(), 0), written_now(g.images.size(), 0),
      dirty(g.images.size(), 0);
  for (const Step &s : steps) {
    if (s.dispatch >= n || seen[s.dispatch])
      return false;
    seen[s.dispatch] = 1;
    if (s.wait) {
      std::fill(read_now.begin(), read_now.end(), uint8_t(0));
      std::fill(written_now.begin(), written_now.end(), uint8_t(0));
      if (s.invalidate)
        std::fill(dirty.begin(), dirty.end(), uint8_t(0));
    }
    Access a;
    if (!AccessOf(g, s.dispatch, phase, a))
      return false;
    for (uint32_t i = 0; i < a.read_count; ++i) {
      const uint32_t image = a.reads[i];
      if (written_now[image] || (check_cache && dirty[image]))
        return false;  // sampled while a job of this stretch stores into it, or through a stale texture cache
      if (writer[image] != want[s.dispatch][i])
        return false;
    }
    for (uint32_t i = 0; i < a.write_count; ++i) {
      const uint32_t image = a.writes[i];
      if (written_now[image] || read_now[image])
        return false;  // two jobs of one stretch on the same image
    }
    for (uint32_t i = 0; i < a.read_count; ++i)
      read_now[a.reads[i]] = 1;
    for (uint32_t i = 0; i < a.write_count; ++i) {
      written_now[a.writes[i]] = 1;
      dirty[a.writes[i]] = 1;
      writer[a.writes[i]] = s.dispatch;
    }
  }
  return writer == want_final;
}

}  // namespace renut::gpu::lsfg_order
