/**
 * @file    gpu/occlusion_count_rule.h
 * @brief   Port 550 (fnxf_xiii-2, 2026-11-26; hardened): a real occlusion query's count with the renderer's own draws taken
 *          off (port 395's renut_occlusion_real, d3d/hooks/state.cpp). Checked by tools/tests/occlusion_count_rule_test.cpp.
 *
 * The GPU's samples-passed counter runs on: a query's count is its END report less its BEGIN. The renderer's own draws
 * made while a game query is open (port 550's stencil passes, eight full-screen draws) are bracketed by a pair of reports
 * of their own, and their difference taken off: on the console those draws do not exist.
 *
 * Port 1250: how many of the host's samples one of the console's is, for the counts of a render scale or an MSAA level other
 * than the game's.
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace renut::gpu {

// The game's samples between its BEGIN (a) and END (b) less the renderer's own (own); never below 0 (a counter gone
// back, more own than counted).
constexpr uint64_t OcclusionGameSamples(uint64_t a, uint64_t b, uint64_t own) {
  const uint64_t all = b >= a ? b - a : 0;
  return all >= own ? all - own : 0;
}

// One exclusion's samples (its two reports' difference; 0 when the counter went back).
constexpr uint64_t OcclusionOwnSamples(uint64_t begin, uint64_t end) { return end >= begin ? end - begin : 0; }

// The pairs of reports for the renderer's own draws, handed out in turn. A pair is known by its number: the count of all handed out
// before it. Port 550 asked for a few a frame; port 1988 for up to four a query, one for each thing that moves by itself, and an answer
// is out for some frames: a ring of 64 came round while a query still named a pair, and that query's count was then lessened by the
// samples of another's draw (a thing in sight hidden), or not known. So: a ring of 1024, and a pair that has gone to a later draw says so.
// One thread hands out; any may ask.
template <uint32_t kPairs>
class OcclusionOwnPairs {
 public:
  static constexpr uint32_t Place(uint32_t number) { return number % kPairs; }
  // The next pair's number. What its reports hold is to be cleared after this, not before.
  uint32_t Take() {
    const uint32_t number = next_++;
    held_[Place(number)].store(number, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    return number;
  }
  // After its reports were read: they were those of 'number' (which was handed out once).
  bool Held(uint32_t number) const {
    std::atomic_thread_fence(std::memory_order_acquire);
    return held_[Place(number)].load(std::memory_order_relaxed) == number;
  }

 private:
  std::atomic<uint32_t> held_[kPairs] = {};
  uint32_t next_ = 0;
};

// Port 1250 (pgr3-nx's rule of 2026-12-01, taken out of BindTargets): 'scale' on each axis, the target's samples a pixel here, the
// guest header's MSAA field (0, 1, 2 for 1, 2, 4 samples).
constexpr float OcclusionDrawRatio(float scale, uint32_t host_samples, uint32_t guest_msaa) {
  return scale * scale * float(host_samples) / float(1u << std::min(guest_msaa & 3u, 2u));
}

// Port 1089 (clos2-nx, 2026-12-26): host samples as the guest's own: divided by the host's samples per guest sample (the
// render scale squared, the host's MSAA over the guest's; 0 or less: not known, taken as 1), rounded, and at least 1 when
// any host sample passed, so that nothing seen reads as hidden.
constexpr uint32_t OcclusionGuestCount(uint64_t host, float ratio) {
  if (ratio > 0.0f && ratio != 1.0f && host)
    host = std::max<uint64_t>(uint64_t(std::min(double(host) / double(ratio) + 0.5, 4294967295.0)), 1);
  return uint32_t(std::min<uint64_t>(host, 0xFFFFFFFFull));
}

// Port 1089 (BAO-NX, 2026-12-26; reworked): a pair's answer kept once it is known. One word: the serial number of the
// BEGIN it answers (plus one, so that an empty word answers none) over the count. The peer kept count + 1 and cleared it at
// the next BEGIN; with the serial inside, an answer stored late for an older BEGIN can never be taken for a newer one's.
constexpr uint64_t OcclusionMemo(uint32_t serial, uint32_t samples) { return uint64_t(uint32_t(serial + 1u)) << 32 | samples; }
constexpr bool OcclusionMemoOf(uint64_t memo, uint32_t serial, uint32_t &samples) {
  if (uint32_t(serial + 1u) == 0 || uint32_t(memo >> 32) != uint32_t(serial + 1u))
    return false;
  samples = uint32_t(memo);
  return true;
}

// Port 1091 (Enslaved-NX, 2026-12-26; reworked): how long an answer may wait for the GPU. A frame's answers come in one
// burst: they share one budget, given again after kBurstGapUs without a wait. A burst whose budget ran out with the count
// still out has gained nothing; kGiveUpBursts of those in a row and the next kRestBursts bursts do not wait at all (the
// peer paid the whole budget every frame where the reports were not submitted yet).
struct OcclusionWaitBudget {
  static constexpr int64_t kBurstGapUs = 10'000;
  static constexpr uint32_t kGiveUpBursts = 4, kRestBursts = 300;
  int64_t budget_us = 0, last_us = 0, used_us = 0;
  uint32_t failed = 0, rest = 0;
  bool started = false, ran_out = false;

  // What may be waited now, in microseconds (0: nothing); 'first': the burst's first question.
  constexpr int64_t Ask(int64_t now_us, bool &first) {
    first = !started || now_us - last_us > kBurstGapUs || now_us < last_us;
    if (first) {
      if (rest)
        --rest;
      else if (!ran_out)
        failed = 0;
      else if (++failed >= kGiveUpBursts)
        rest = kRestBursts, failed = 0;
      started = true;
      ran_out = false;
      used_us = 0;
    }
    last_us = now_us;
    return rest || used_us >= budget_us ? 0 : budget_us - used_us;
  }
  // A wait ended after 'us', the count in or not.
  constexpr void Waited(int64_t now_us, int64_t us, bool in) {
    last_us = now_us;
    used_us += us > 0 ? us : 0;
    ran_out = ran_out || (!in && used_us >= budget_us);
  }
};


// Port 2021 (juiced2-nx, EN07Z, 2026-12-28): how D3DQuery_Issue(END) marks a query object issued. XDK 2.0.11164 sets bit 0x40 of
// the byte at +20; XDK 2.0.5632 writes 1 to the byte at +16 and leaves +20 alone (Juiced 2, sub_82394A10): read as the later form,
// no query of such a game was ever answered, and whatever it hides by a query came and went with what the sample blocks held
// (Juiced 2's flashing spectators). The rest of the object is the same in both: the type at +4, the fence at +24, the block
// pointers from +28, their number at +148. The port's hook names the form; it is not guessed, for +16 holds other data in the
// later object.
enum class QueryForm : uint32_t { kBitAt20 = 0, kByteAt16 = 1 };
constexpr bool QueryIssued(const uint8_t *query, QueryForm form) {
  return form == QueryForm::kByteAt16 ? query[16] == 1 : (query[20] & 0x40) != 0;
}

// Port 1092 (Street12-NX): the records of an occlusion query batch that still hold the sentinel the XDK filled them with
// get the GPU's answer: zeroed, Total_A (+0) and ZPass_A (+16) = 'samples', little-endian. 'rising': record n gets
// samples * (n + 1), so that two records' difference is never 0. A record answered before is left alone. The number
// answered.
constexpr uint32_t kOcclusionRecordBytes = 32;
inline uint32_t AnswerOcclusionRecords(uint8_t *data, uint32_t records, uint32_t samples, bool rising) {
  uint32_t answered = 0;
  for (uint32_t n = 0; n < records; ++n) {
    uint8_t *r = data + size_t(n) * kOcclusionRecordBytes;
    bool sentinel = false;
    for (uint32_t w = 0; w < kOcclusionRecordBytes && !sentinel; w += 4)
      sentinel = r[w] == 0xFF && r[w + 1] == 0xFF && r[w + 2] == 0xFE && r[w + 3] == 0xED;
    if (!sentinel)
      continue;
    const uint32_t v = rising ? samples * (n + 1) : samples;
    for (uint32_t i = 0; i < kOcclusionRecordBytes; ++i)
      r[i] = i < 4 ? uint8_t(v >> (8 * i)) : i >= 16 && i < 20 ? uint8_t(v >> (8 * (i - 16))) : 0;
    ++answered;
  }
  return answered;
}

}  // namespace renut::gpu
