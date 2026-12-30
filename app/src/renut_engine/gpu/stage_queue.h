// Port 1650 (host code round 2, 2026-12-27): the chunks of commands on their way from the render thread to the command stage's thread, and
// how the two wait for each other. (banjo_renut_record.cpp; tools/tests/stage_queue_test.py drives this header.)
//
// It was a deque, a free list and two counters under one mutex, which the render thread took twice a chunk and the stage twice a chunk and once
// at every look for work: every 200 us, some 44 times a frame, nearly all of them in vain. Now there is no lock on the usual way:
//  - one thread hands over (the render thread, or another one with the renderer's lock), one takes. A chunk stands in the next of kPlaces places
//    behind each other, whose number says that it is there: one line to look at, and the same one has what to play;
//  - the stage says how many it has played: the one that hands over takes the buffers back by that count, nothing is given back;
//  - who waits says for what (a number of chunks played, or a call made) and is woken when that is reached: once a wait, not at every chunk.
//
// The sleeps are wake_once.h's on a word (port 1658; they had a mutex and a condition variable): the waiter reads the word, says that it waits and then
// looks once more; the other one shows what it did, reads whether somebody waits, and then changes the word and wakes. All of it is sequentially
// consistent, so one of the two sees the other, and a change of the word between that look and the sleep ends the sleep at once.
#pragma once

#include <atomic>
#include <cstdint>

#include "renut_engine/gpu/backend/wake_once.h"

namespace banjo::renut_gpu::record {

template <typename What, uint32_t kPlaces>
class StageQueue {
  static_assert(kPlaces && (kPlaces & (kPlaces - 1)) == 0);
  static constexpr uint64_t kNobody = UINT64_MAX;

public:
  // ---- The thread that hands over ----
  uint64_t Handed() const { return handed_; }  // how many so far
  uint64_t Played() const { return played_.load(std::memory_order_acquire); }
  // The one handed over as number 'n' (from 0), until number n + kPlaces is.
  const What &At(uint64_t n) const { return places_[n & (kPlaces - 1)].what; }
  // The next one. Fewer than kPlaces may be waiting (Handed, Played). 'once' (asked only if the stage sleeps): wake_once.h's TakeWake;
  // 'woken' is called before the stage is woken. Answers whether it was.
  template <typename Once, typename Woken>
  bool Hand(const What &what, Once &&once, Woken &&woken) {
    const uint64_t n = handed_++;
    Place &place = places_[n & (kPlaces - 1)];
    place.what = what;
    place.number.store(n + 1, std::memory_order_seq_cst);
    __builtin_prefetch(&places_[(n + 1) & (kPlaces - 1)], 1);  // (the next hand-over's)
    if (!sleeping_.load(std::memory_order_seq_cst) || !::renut::gpu::render_thread::TakeWake(sleeping_, once()))
      return false;
    woken();
    work_.Wake(false);
    return true;
  }
  // Until 'n' have been played.
  void WaitPlayed(uint64_t n) {
    WaitUntil(wait_played_, n, played_);
  }

  // ---- Any thread ----
  uint64_t CallsMade() const { return calls_.load(std::memory_order_acquire); }  // the last CallMade
  void WaitCall(uint64_t serial) {
    WaitUntil(wait_call_, serial, calls_);
  }
  // Everything played before: the stage's thread leaves (Next is null and Stopping), and this returns once it has.
  void Stop() {
    stop_.store(true, std::memory_order_seq_cst);
    work_.Wake(true);
    for (;;) {
      const uint32_t word = done_.Read();
      if (left_.load(std::memory_order_seq_cst))
        return;
      done_.Sleep(word);
    }
  }

  // ---- The stage's thread ----
  const What *Next() const {  // the next to play, null: none
    const Place &place = places_[mine_ & (kPlaces - 1)];
    return place.number.load(std::memory_order_acquire) == mine_ + 1 ? &place.what : nullptr;
  }
  bool Stopping() const { return stop_.load(std::memory_order_acquire); }
  void Sleep() {  // until there is one, or it is to stop
    const Place &place = places_[mine_ & (kPlaces - 1)];
    ::renut::gpu::render_thread::SleepOnWord(
        sleeping_, work_.Word(),
        [&] { return place.number.load(std::memory_order_seq_cst) == mine_ + 1 || stop_.load(std::memory_order_seq_cst); },
        [&](uint32_t word) { work_.Sleep(word); });
    sleeping_.store(false, std::memory_order_relaxed);
  }
  void CallMade(uint64_t serial) { calls_.store(serial, std::memory_order_seq_cst); }
  // The one Next gave is played, its calls made. 'always': whoever waits is woken now, whatever for.
  void NextPlayed(bool always) {
    const uint64_t n = ++mine_;
    played_.store(n, std::memory_order_seq_cst);
    const uint64_t for_played = wait_played_.load(std::memory_order_seq_cst), for_call = wait_call_.load(std::memory_order_seq_cst);
    if (for_played <= n || for_call <= calls_.load(std::memory_order_relaxed) || (always && (for_played & for_call) != kNobody))
      WakeWaiting();
  }
  void Left() {  // the thread's last word
    left_.store(true, std::memory_order_seq_cst);
    done_.Wake(true);
  }

private:
  struct Place {
    std::atomic<uint64_t> number{0};  // of the one that stands here, from 1
    What what{};
  };

  void WaitUntil(std::atomic<uint64_t> &target, uint64_t want, const std::atomic<uint64_t> &reached) {
    while (reached.load(std::memory_order_seq_cst) < want) {
      const uint32_t word = done_.Read();  // (before the target is written: a wake from then on has changed it)
      // (Written again before every sleep: the wake of another's wait has cleared both. With several, the nearest: the others look again then.)
      uint64_t nearest = target.load(std::memory_order_seq_cst);
      while (want < nearest && !target.compare_exchange_weak(nearest, want, std::memory_order_seq_cst)) {
      }
      if (reached.load(std::memory_order_seq_cst) >= want)
        return;
      done_.Sleep(word);
    }
  }
  [[gnu::noinline]] void WakeWaiting() {
    wait_played_.store(kNobody, std::memory_order_seq_cst);
    wait_call_.store(kNobody, std::memory_order_seq_cst);
    done_.Wake(true);  // (its change of the word after both: who wrote a target that this cleared read the word before)
  }

  alignas(64) uint64_t handed_ = 0;             // written by the one that hands over
  alignas(64) uint64_t mine_ = 0;               // by the stage's thread, as the next two
  std::atomic<uint64_t> played_{0}, calls_{0};
  alignas(64) std::atomic<bool> sleeping_{false}, stop_{false};
  std::atomic<uint64_t> wait_played_{kNobody}, wait_call_{kNobody};
  std::atomic<bool> left_{false};
  ::renut::gpu::render_thread::WakeWord work_, done_;  // one handed over, or to stop; what somebody waits for
  alignas(64) Place places_[kPlaces];
};

// Port 1658 (in-run A/B 1157): whether the stage looks for the next chunk before it sleeps. The looks are there for the gaps within a frame; behind the
// frame's present the next chunk comes when the display has given an image, 13 ms later, and all of them are in vain, every frame. A place in the frame is
// told by the last call the chunk before it made (none: null), and where the last kSure gaps were all long the stage sleeps at once. One short gap
// there and it looks again. Long is twice the time the looks take: such a gap ended in the sleep before too, so nobody is woken more often.
class StageGaps {
public:
  static constexpr uint32_t kSure = 4;
  bool Long(const void *place) const {
    for (const Row &row : rows_)
      if (row.place == place)
        return row.sure >= kSure;
    return false;
  }
  void Note(const void *place, bool is_long) {
    for (Row &row : rows_)
      if (row.place == place) {
        row.sure = !is_long ? 0 : row.sure < kSure ? row.sure + 1 : kSure;
        return;
      }
    rows_[next_++ % kRows] = {place, is_long ? 1u : 0u};
  }

private:
  static constexpr uint32_t kRows = 8;  // (five kinds in a frame: a kick, the submit, the present, the image taken, none)
  struct Row {
    const void *place = nullptr;
    uint32_t sure = 0;
  };
  Row rows_[kRows];
  uint32_t next_ = 1;  // (the first row starts as the chunk's without a call)
};

}  // namespace banjo::renut_gpu::record
