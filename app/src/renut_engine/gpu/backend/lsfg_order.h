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
[[gnu::cold]] inline bool AccessOf(const ::lsfg::graph::Graph &g, uint32_t dispatch, uint32_t phase, Access &out) {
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

// Port 1210 (fh1-nx, KazekiKitten, 2026-12-26): a chain with some dispatches left out (lsfg_light.h): 'skip' has a byte
// for each of the graph's dispatches, 1 not run. Null: every one runs, as before.
using Skip = std::vector<uint8_t>;
inline bool Skipped(const Skip *skip, uint32_t dispatch) { return skip && (*skip)[dispatch] != 0; }

// The phase's dispatches in waves. false (and out empty) when the graph cannot be read: the caller keeps the graph's
// own order.
[[gnu::cold]] inline bool Waves(const ::lsfg::graph::Graph &g, uint32_t phase, std::vector<Step> &out, const Skip *skip = nullptr) {
  out.clear();
  const uint32_t n = uint32_t(g.dispatches.size());
  if (n == 0 || (skip && skip->size() != n))
    return false;
  constexpr int32_t kNone = -1;
  std::vector<int32_t> last_write(g.images.size(), kNone), last_read(g.images.size(), kNone);
  std::vector<int32_t> wave(n, 0);
  std::vector<uint32_t> order;
  order.reserve(n);
  for (uint32_t d = 0; d < n; ++d) {
    if (Skipped(skip, d))
      continue;
    order.push_back(d);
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
  const uint32_t kept = uint32_t(order.size());
  if (kept == 0)
    return false;
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return wave[a] < wave[b]; });
  // The texture cache: dropped at a wave's wait when the wave samples an image stored into since the last drop (the
  // frame begins with one).
  std::vector<uint8_t> dirty(g.images.size(), 0);
  out.reserve(kept);
  for (uint32_t at = 0; at < kept;) {
    uint32_t end = at;
    while (end < kept && wave[order[end]] == wave[order[at]])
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
[[gnu::cold]] inline bool GraphOrder(const ::lsfg::graph::Graph &g, uint32_t phase, std::vector<Step> &out) {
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
// With 'skip' (port 1210): the graph's order without those dispatches, none of which may be among the steps.
[[gnu::cold]] inline bool SameResult(const ::lsfg::graph::Graph &g, uint32_t phase, const std::vector<Step> &steps,
                       bool check_cache = true, const Skip *skip = nullptr) {
  const uint32_t n = uint32_t(g.dispatches.size());
  if (n == 0 || (skip && skip->size() != n))
    return false;
  uint32_t kept = 0;
  for (uint32_t d = 0; d < n; ++d)
    kept += !Skipped(skip, d);
  if (steps.size() != kept)
    return false;
  constexpr uint32_t kBefore = 0xFFFFFFFFu;  // the image's contents from before this frame
  // The graph's order: what each dispatch reads.
  std::vector<uint32_t> writer(g.images.size(), kBefore);
  std::vector<std::vector<uint32_t>> want(n);
  for (uint32_t d = 0; d < n; ++d) {
    if (Skipped(skip, d))
      continue;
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
    if (s.dispatch >= n || seen[s.dispatch] || Skipped(skip, s.dispatch))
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

// Port 2006: the chain in two parts, for a frame of several generated pictures, or of none (renut_lsfg_mode 4). A chain of one generated picture
// has two stages: the first reads the real frames, the second makes the picture of one time between them. The second is run once for each
// picture, each time with another time in its constants.
inline bool OfPicture(const ::lsfg::graph::Graph &g, uint32_t dispatch) { return g.dispatches[dispatch].stage != 0; }

// Whether that gives each picture what a chain of its own would: in every phase the picture's stage comes after the first, stores into no image
// the first stage samples or stores into, and samples of its own images only what it has stored since it began (nothing of the last frame, whose
// last picture was of another time). Then neither a second run nor a frame without one changes anything but the picture.
[[gnu::cold]] inline bool PictureRepeats(const ::lsfg::graph::Graph &g, uint32_t phases, const Skip *skip = nullptr) {
  const uint32_t n = uint32_t(g.dispatches.size());
  if (n == 0 || phases == 0 || g.config.generated_frames != 1 || (skip && skip->size() != n))
    return false;
  constexpr uint8_t kFirst = 1, kPicture = 2;
  std::vector<uint8_t> stored(g.images.size(), 0);  // by which stage, in any phase
  bool picture = false;
  for (uint32_t d = 0; d < n; ++d) {
    if (Skipped(skip, d))
      continue;
    if (picture && !OfPicture(g, d))
      return false;
    picture = OfPicture(g, d);
    for (uint32_t phase = 0; phase < phases; ++phase) {
      Access a;
      if (!AccessOf(g, d, phase, a))
        return false;
      for (uint32_t i = 0; i < a.write_count; ++i)
        stored[a.writes[i]] |= picture ? kPicture : kFirst;
    }
  }
  if (!picture)
    return false;
  for (const uint8_t by : stored)
    if (by == (kFirst | kPicture))
      return false;
  for (uint32_t phase = 0; phase < phases; ++phase) {
    std::vector<uint8_t> made(g.images.size(), 0);
    for (uint32_t d = 0; d < n; ++d) {
      if (Skipped(skip, d))
        continue;
      Access a;
      (void)AccessOf(g, d, phase, a);
      for (uint32_t i = 0; i < a.read_count; ++i)
        if (stored[a.reads[i]] == kPicture && !made[a.reads[i]])
          return false;
      for (uint32_t i = 0; i < a.write_count; ++i)
        made[a.writes[i]] = 1;
    }
  }
  return true;
}

// What Waves leaves out for one part of the chain. Between the parts the caller puts a wait with the texture cache drop.
[[gnu::cold]] inline Skip SkipForPart(const ::lsfg::graph::Graph &g, bool picture, const Skip *skip = nullptr) {
  Skip out(g.dispatches.size(), 0);
  for (uint32_t d = 0; d < out.size(); ++d)
    out[d] = Skipped(skip, d) || OfPicture(g, d) != picture;
  return out;
}
// The two parts of a phase as one frame of one picture runs them (what SameResult is asked about).
inline std::vector<Step> PartsAsOne(const std::vector<Step> &first, const std::vector<Step> &picture) {
  std::vector<Step> out = first;
  out.insert(out.end(), picture.begin(), picture.end());
  if (out.size() > first.size())
    out[first.size()].wait = out[first.size()].invalidate = true;
  return out;
}

}  // namespace renut::gpu::lsfg_order
