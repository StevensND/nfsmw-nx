// renut-ultimate (port 1733, 2026-12-27; memory_helpers_rest_us): the memory helpers (rex/runahead.h, rex/trail.h) sleep while no game
// thread can post.
//
// Why: both looked at the rings by the clock. In Katamari's hub (console, C93_DIR) the run-ahead helper woke 74 times a frame and the trail's
// 56 times, 1.8 microseconds each, nearly always for nothing: the game's threads run for a fifth of a frame and wait for the rest of it.
//
// What: a game thread says when it goes into a wait the kernel ends, and when it is back (Blocked). A helper whose posting threads are all in
// such a wait, and have been since its last look, sleeps on a word (Rest) until the first of them is back, which wakes it (Back), or
// for memory_helpers_rest_us. While one of them runs, or is in a wait that nobody tells of, the helper looks by the clock as before. So the
// posts of these threads are never found later than before, and the first look after a wait comes at once. A thread that hardly ever posts (the
// run-ahead's: fewer than 80 a second; the trail's: one that is not followed) wakes nobody: its posts may be found a rest later.
//
// The helpers only prefetch: a wake-up lost here would cost a late look, never the game.
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/thread/own_line.h>  // port 1911

struct PPCContext;

namespace rex::helper_rest {

enum : uint32_t { kRunahead = 0, kTrail = 1, kHelpers = 2 };

// A game thread as the helpers see it. On a line of its own: the thread writes it at every wait.
struct alignas(64) Poster {
  std::atomic<uint32_t> turns{0};  // odd: in a wait; even: it runs. Only its thread writes it, and it only grows
  std::atomic<uint32_t> wakes{0};  // bit k: helper k wants to be woken when this thread is back (the helpers write it)
  std::atomic<const PPCContext*> of{nullptr};
};
// What a helper sleeps on.
struct alignas(64) Bell {
  std::atomic<uint32_t> rings{0};  // the word: another number at every ring
  std::atomic<uint32_t> rests{0};  // 1: the helper sleeps, or is about to
  std::atomic<uint64_t> rung{0};   // the clock at the last ring (port 1853: how long the helper takes to come)
};
constexpr uint32_t kMostPosters = 64;
REX_IN_PROGRAM inline constinit Bell g_bells[kHelpers];  // (port 1911: not through the table of addresses)
REX_IN_PROGRAM inline constinit Poster g_posters[kMostPosters];
// This thread's; null: a thread of the host's, or one too many: nothing is said of it. (Port 1911: it stands in the thread's OwnLine.)
struct MyPoster {
  operator Poster*() const noexcept { return thread::Own().poster; }
  Poster* operator=(Poster* p) const noexcept { return thread::Own().poster = p; }
};
inline constexpr MyPoster t_poster;

// Wakes the helper whatever it waits for (sdk/src/core/runahead.cpp).
void Ring(Bell& bell) noexcept;

// The helpers that want to be woken: one function for every wait and sleep (port 1911; it stood in each of them, twice over).
[[gnu::noinline]] inline void RingThose(uint32_t wakes) noexcept {
  for (uint32_t k = 0; k < kHelpers; ++k) {
    Bell& bell = g_bells[k];
    if ((wakes >> k & 1u) && bell.rests.load(std::memory_order_relaxed) && bell.rests.exchange(0, std::memory_order_relaxed)) [[unlikely]]
      Ring(bell);
  }
}

// The thread is back from its wait. The full barrier: either the helper sees that it runs, or it sees that the helper sleeps.
inline void Back(Poster& me) noexcept {
  me.turns.store((me.turns.load(std::memory_order_relaxed) | 1u) + 1u, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (const uint32_t wakes = me.wakes.load(std::memory_order_relaxed)) RingThose(wakes);
}

// Around a wait in the kernel, on the waiting thread. (blocks false: a poll, nothing is said.)
class Blocked {
 public:
  explicit Blocked(bool blocks = true) noexcept : Blocked(blocks ? static_cast<Poster*>(t_poster) : nullptr) {}
  // (Port 1911: for a caller that has its OwnLine.)
  explicit Blocked(Poster* me) noexcept : me_(me) {
    // (release: whoever sees the odd number sees every post before it)
    if (me_) me_->turns.store((me_->turns.load(std::memory_order_relaxed) + 1u) | 1u, std::memory_order_release);
  }
  ~Blocked() {
    if (me_) Back(*me_);
  }
  Blocked(const Blocked&) = delete;
  Blocked& operator=(const Blocked&) = delete;

 private:
  Poster* const me_;
};

// The threads a helper listens to, gone over: their turns' sum while all of them wait (never 0), else 0. The numbers only grow, so the same sum
// twice says that none of them has run in between.
class Still {
 public:
  void Add(const Poster* p) noexcept {
    const uint32_t turns = p ? p->turns.load(std::memory_order_acquire) : 0u;
    all_ &= turns;
    sum_ += turns;
  }
  uint64_t Sum() const noexcept { return (all_ & 1u) ? sum_ : 0u; }

 private:
  uint32_t all_ = 1;
  uint64_t sum_ = 1;
};

// The helper's sleep: `still` is what `now()` (a Still's sum) said before the look that found nothing. False: one of the threads has run since, and
// the helper looks again instead. wait(word, seen): sleeps while the word is `seen`, as long as the caller likes.
template <class Now, class Wait>
inline bool Rest(Bell& bell, uint64_t still, Now&& now, Wait&& wait) {
  const uint32_t seen = bell.rings.load(std::memory_order_acquire);
  bell.rests.store(1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  const bool rests = still != 0 && now() == still;
  if (rests) wait(bell.rings, seen);
  bell.rests.store(0, std::memory_order_relaxed);
  return rests;
}

// Port 1846 (2026-12-27; memory_helpers_busy_pct): whether the game has time to spare. While all its threads together use less than `pct` per
// cent of one core, no frame waits for them, not even if each of them waits for the one before: then what the helpers save such a thread
// is a longer wait for the next frame, and what they use themselves is more (console, Beautiful Katamari, the trail and the main thread: 0.10 ms
// a frame saved for 0.28 in the hub, about 0.08 for 0.5 to 0.9 in a level at 1963 MHz).
class Slack {
 public:
  static constexpr uint32_t kCalm = 3;
  // A second is over, in which the threads used `used` ticks of a core and the clock went on by `took`. Busy counts at once, calm after kCalm
  // seconds in a row an eighth below the mark. pct 0: never.
  bool Second(uint64_t used, uint64_t took, uint32_t pct) noexcept {
    if (!pct || !took || used * 100 >= took * pct) {
      calm_ = 0;
    } else if (used * 800 < took * pct * 7) {
      if (calm_ < kCalm) ++calm_;
    } else if (calm_ < kCalm) {
      calm_ = 0;
    }
    return calm_ == kCalm;
  }

 private:
  uint32_t calm_ = 0;
};
inline constinit std::atomic<bool> g_spare{false};  // the trail's helper says so, once a second (sdk/src/core/trail.cpp)
constexpr int64_t kSpareRest = 50000000;            // ns: how long a helper sleeps at a time then

inline void Wants(Poster* p, uint32_t helper, bool wants) noexcept {
  if (!p) return;
  if (wants)
    p->wakes.fetch_or(1u << helper, std::memory_order_relaxed);
  else
    p->wakes.fetch_and(~(1u << helper), std::memory_order_relaxed);
}

// A guest thread's start, on the thread itself, before the helpers hear of it; and its end, on any thread, after they have let go of it.
inline Poster* ThreadStarts(const PPCContext* ctx) noexcept {
  for (Poster& p : g_posters) {
    const PPCContext* nobody = nullptr;
    if (p.of.load(std::memory_order_relaxed) || !p.of.compare_exchange_strong(nobody, ctx, std::memory_order_acq_rel)) continue;
    p.wakes.store(0, std::memory_order_relaxed);
    p.turns.store((p.turns.load(std::memory_order_relaxed) | 1u) + 1u, std::memory_order_relaxed);  // (it runs)
    return t_poster = &p;
  }
  return t_poster = nullptr;
}
inline void ThreadEnds(const PPCContext* ctx) noexcept {
  if (!ctx) return;
  for (Poster& p : g_posters) {
    if (p.of.load(std::memory_order_acquire) != ctx) continue;
    if (t_poster == &p) t_poster = nullptr;
    p.of.store(nullptr, std::memory_order_release);
  }
}

}  // namespace rex::helper_rest
