// Port 1800 (mf2_nx, MasaGratoR, its pull request 3 of 2026-12-27; renut_direct): who does the renderer's work when there is no render thread.
//
// The renderer is one thread's at a time: its "turn". A thread that has work tries to take the turn. If it gets it, it does what was
// left there, then its own work, then what was left meanwhile, and gives the turn back. If another thread has it (or this one
// has it already: work made by work), the item is left in a list, in order, for whoever has the turn.
//
// No item is lost: Leave counts the item before it looks at the turn again (Try), Done gives the turn back before it looks at the
// count (Left): all four are sequentially consistent, so one of the two sees the other's. A thread's own items keep their
// order: it runs what was left (its own earlier items among them) before a new one.
//
// mf2_nx has a mutex, a flag of each thread and a fence behind the unlock; here the turn is one word that names the thread: no kernel
// call, no thread-local storage (a call on the Switch), and "is it me?" is a load and a compare.
//
// Nothing of the renderer is used here: tools/tests/direct_turn_test.py runs it with many threads.
#pragma once

#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace renut::gpu::direct {

// Port 1818 (2026-12-27): what a release store orders, for the stores behind it, however many: no load and no store before it is seen after them.
// Two locks let go one after the other, each with a release store of its own (stlr), waited twice until every store before was through, and the
// core with them: half of what a held draw's push took on the console (S16F, a level) stood there. The two barriers here order the loads and the
// stores before with the stores behind alone; what is read next does not wait.
[[gnu::always_inline]] inline void BeforeRelease() {
#if defined(__aarch64__) && defined(__GNUC__)
  __asm__ volatile("dmb ishld\n\tdmb ishst" ::: "memory");
#else
  std::atomic_thread_fence(std::memory_order_release);
#endif
}

// Port 1871 (2026-12-28): a thread as the turn's word names it: a number of its own, even (kShort), never 0. Half a word, so that the turn has room
// beside another lock (Door).
using Key = uint32_t;
// Port 1825: with a thread's number: a short hold of the turn (Turn::TryShort).
constexpr Key kShort = 1;
[[gnu::always_inline]] inline Key ThisThreadKey() {
#if defined(__SWITCH__) && defined(__aarch64__)
  uint64_t region;  // (its thread region's address, one per thread: 512 bytes on 512, below 2^39; no call as thread-local storage is there)
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(region));
  return Key(region >> 8);
#else
  static thread_local Key own = 0;
  if (!own) [[unlikely]] {
    static std::atomic<Key> last{0};
    own = last.fetch_add(2, std::memory_order_relaxed) + 2;
  }
  return own;
#endif
}

// Port 1871 (2026-12-28; renut_direct_one_word): the drawing side's lock (backend/queued.cpp ChainMutex, 'flag') and the renderer's turn ('who', where
// Turn::Attach has put it) in one word of the machine. A held draw needs both, the lock for its record and the turn for its place in the list
// (direct_batch.h), and took them one after the other: the second exchange, behind the record's stores, waited until those were through (35 of a
// level's 168 samples and more). TryBoth takes the two with one exchange before anything of the draw is written, and LetBothGo gives them
// back with one store. Everybody else takes and gives back his half as ever, by an access of its size: each such access is one of the whole word to
// the processor (an exclusive or a locked one), so neither half is ever lost, and a half that is taken makes TryBoth fail.
struct alignas(8) Door {
  std::atomic<bool> flag{false};
  uint8_t none[3] = {};  // (always 0)
  std::atomic<Key> who{0};

  // Both, if both are free: the lock, and the turn for a short hold.
  [[gnu::always_inline]] inline bool TryBoth(Key me) {
    uint64_t free = 0;
    return __atomic_compare_exchange_n(Both(), &free, uint64_t(me | kShort) << 32 | 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
  }
  // By whoever has both: all it has done is seen by whoever takes either.
  [[gnu::always_inline]] inline void LetBothGo() {
    BeforeRelease();
    __atomic_store_n(Both(), uint64_t(0), __ATOMIC_RELAXED);
  }

private:
  typedef uint64_t __attribute__((may_alias)) Word;
  [[gnu::always_inline]] inline Word *Both() { return reinterpret_cast<Word *>(this); }
};
static_assert(std::endian::native == std::endian::little && sizeof(std::atomic<bool>) == 1 && sizeof(Door) == 8 && offsetof(Door, who) == 4);

// Port 1811: the holder's own words, on the line it has anyway: when it took the turn, the time spent in turns since the last frame's end
// (both in the holder's ticks), and the items and draws done by the thread that made them (read by the 10 s line).
struct Spent {
  uint64_t since = 0, ticks = 0;
  std::atomic<uint64_t> items{0};
  uint32_t *lock = nullptr;  // (port 1814: the renderer's mutex, its word: render_thread.cpp BeginDirect)
  uint32_t held = 0;  // port 1823: the draws that wait in direct_batch.h's list
  uint32_t most = 0;  // port 1875: so many of them make this row full (held_push.h; 0: the first one, and then it is set)
  [[gnu::always_inline]] void Count(uint64_t n = 1) { items.store(items.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
};
// The turn's line. Port 1871: a type of its own, for whoever has the turn by Door::TryBoth.
struct alignas(64) TurnWords {
  std::atomic<Key> *who = &own;  // the turn's word: this one, or a Door's
  std::atomic<Key> own{0};
  std::atomic<uint32_t> count{0};  // what is left (Turn::left_)
  std::atomic<uint64_t> waits{0};
  Spent spent;

  TurnWords() = default;
  TurnWords(const TurnWords &) = delete;
  TurnWords &operator=(const TurnWords &) = delete;
};
static_assert(sizeof(TurnWords) == 64);
// Where a Turn has its line: in itself, or (the program's one) by its name, which a file that knows no Item has too.
template <TurnWords *kWords>
struct TurnLine {
  static constexpr TurnWords &words = *kWords;
  static constexpr Spent &spent = kWords->spent;
};
template <>
struct TurnLine<nullptr> {
  TurnWords words;
  Spent &spent = words.spent;
};

template <typename Item, TurnWords *kWords = nullptr>
class Turn : public TurnLine<kWords> {
  using TurnLine<kWords>::words;

public:
  // Port 1871: the turn's word is 'who' from now on. Before the turn is taken for the first time.
  void Attach(std::atomic<Key> &who) { words.who = &who; }
  // This thread has the turn.
  [[gnu::always_inline]] bool Mine(Key me) const { return words.who->load(std::memory_order_relaxed) == me; }
  // Takes the turn if nobody has it (nor this thread).
  [[gnu::always_inline]] bool Try(Key me) {
    Key nobody = 0;
    return words.who->compare_exchange_strong(nobody, me, std::memory_order_seq_cst, std::memory_order_seq_cst);
  }
  // Port 1825: a short hold, for a few loads and stores of the holder's own (a draw put into direct_batch.h's list) and nothing that calls or
  // waits. Its holder does not look at Left() behind it: that load, and an exchange with an order for the stores before it, each waited until the
  // draw's record, just written, was through. So nothing is left with a short hold: who leaves an item waits for its end (TryPast).
  static constexpr Key kShort = direct::kShort;  // ('me' is even)
  [[gnu::always_inline]] bool TryShort(Key me) {
    Key nobody = 0;
    return words.who->compare_exchange_strong(nobody, me | kShort, std::memory_order_acquire, std::memory_order_relaxed);
  }
  [[gnu::always_inline]] void DoneShort() { words.who->store(0, std::memory_order_release); }
  // Port 1818: the same by whoever called: BeforeRelease(), and a 0 stored here.
  [[gnu::always_inline]] std::atomic<Key> *ShortWord() { return words.who; }
  // The short hold goes on as a usual one: Done() and the look at Left() behind it.
  [[gnu::always_inline]] void Stay(Key me) { words.who->store(me, std::memory_order_relaxed); }
  // Port 1871: this thread has the turn for a short hold (Door::TryBoth: other code of its own may be called in between).
  [[gnu::always_inline]] bool MineShort(Key me) const { return words.who->load(std::memory_order_relaxed) == (me | kShort); }
  // ... and a usual hold that goes on as a short one. Behind it the look at Left(), as behind Done(): what was left meanwhile was left with a usual
  // hold, whose holder looks; from here on whoever leaves something waits for the short hold's end.
  void Shorten(Key me) { words.who->store(me | kShort, std::memory_order_seq_cst); }
  // Try, for whoever has left something: false only when somebody has the turn who will look at Left() after giving it back.
  bool TryPast(Key me) {
    for (uint32_t looks = 0;;) {
      Key who = 0;
      if (words.who->compare_exchange_strong(who, me, std::memory_order_seq_cst, std::memory_order_seq_cst))
        return true;
      if (!(who & kShort))
        return false;
      if (++looks > 64) {  // (its holder was stopped by the system, on this core perhaps)
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        looks = 0;
      }
    }
  }
  // Takes it, waiting for whoever has it. Never by its holder.
  void Take(Key me) {
    Take(me, [] {});
  }
  // Port 1822: the same; 'lend' is called before each sleep: a wait for something else that the holder has, in which the system runs it at the
  // waiter's priority if its own is lower.
  template <typename Lend>
  void Take(Key me, Lend &&lend) {
    if (Try(me))
      return;
    words.waits.fetch_add(1, std::memory_order_relaxed);
    for (uint32_t looks = 0, most = 64;;) {
      while (words.who->load(std::memory_order_relaxed)) {
        // A few looks, then sleeps: the holder may be a thread of lower priority on this core, which a yield would not let run. After each sleep more
        // looks than before, up to a few draws' time (port 1822): with one look, and with 64 too, a turn that others take and give back all the
        // time was hardly ever seen free (200 ms and more with five threads that draw).
        if (++looks > most) {
          lend();
          if (!words.who->load(std::memory_order_relaxed))
            break;
          std::this_thread::sleep_for(std::chrono::microseconds(50));
          looks = 0;
          most = most < 4096 ? most * 2 : most;
        }
      }
      if (Try(me))
        return;
    }
  }
  // The holder gives it back, and looks at Left() behind it.
  [[gnu::always_inline]] void Done() { words.who->store(0, std::memory_order_seq_cst); }
  // Items are waiting for whoever has the turn.
  [[gnu::always_inline]] bool Left() const { return words.count.load(std::memory_order_seq_cst) != 0; }
  // Port 1811: the same for the holder, before it gives the turn back: what this thread left itself is always seen, another thread's at the
  // latest by the Left() behind Done(). (A load with an order of its own waits for the stores before it, a draw's at the draw's end.)
  [[gnu::always_inline]] bool LeftHere() const { return words.count.load(std::memory_order_relaxed) != 0; }
  // Port 1823: the same, or draws are held (direct_batch.h): what the holder has to do before anything of its own. The held ones go first: they
  // were put there with nothing left before them.
  [[gnu::always_inline]] bool Waiting() const { return (words.count.load(std::memory_order_relaxed) | words.spent.held) != 0; }

  // Any thread: 'item' for whoever has the turn; behind it, unless this thread has it, the caller tries for the turn itself.
  void Leave(Item &&item) {
    std::lock_guard lock(mutex_);
    left_.push_back(std::move(item));
    ++left_so_far_;
    words.count.store(uint32_t(left_.size()), std::memory_order_seq_cst);
  }
  // The holder: all that was left, in order, those that 'run' leaves itself too.
  template <typename Run>
  void RunLeft(Run &&run) {
    while (Left()) {
      {
        std::lock_guard lock(mutex_);
        batch_.swap(left_);
        words.count.store(0, std::memory_order_seq_cst);
      }
      for (Item &item : batch_)
        run(item);
      batch_.clear();
    }
  }

  // Port 1822: the lock of what is left, for whoever has the turn: no thread stands in Leave while it is held.
  std::unique_lock<std::mutex> HoldLeft() { return std::unique_lock(mutex_); }

  uint64_t LeftSoFar() {
    std::lock_guard lock(mutex_);
    return left_so_far_;
  }
  uint64_t TakenAfterWait() const { return words.waits.load(std::memory_order_relaxed); }

private:
  alignas(64) std::mutex mutex_;    // left_, left_so_far_
  std::vector<Item> left_;
  uint64_t left_so_far_ = 0;
  std::vector<Item> batch_;         // the holder's
};

}  // namespace renut::gpu::direct
