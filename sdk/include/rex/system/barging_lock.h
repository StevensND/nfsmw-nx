/**
 * @file    rex/system/barging_lock.h
 * @brief   Port 1170 (mf2_nx, MasaGratoR's kernel_critsec_barging, 2026-12-26; reworked): a guest critical section
 *          taken without the kernel's hand-over, and the meter that names the sections that need it. Used by
 *          kernel/xboxkrnl/xboxkrnl_rtl.cpp; checked by tools/tests/barging_lock_test.cpp (threads) and
 *          tools/tests/barging_lock_model_test.py (every interleaving of a small model).
 *
 * The kernel's critical section hands the lock to the waiter it wakes: lock_count keeps it for that thread until it
 * runs. On three busy Switch cores a woken thread runs 1-20 ms later, while the section is held for some 50 us: every
 * thread that comes by meanwhile queues behind a thread that is not running yet, and is handed the lock in its turn the
 * same slow way. That is a lock convoy: it does not end by itself (Mafia II, the peer's run: its main thread waited
 * 1.7 s of every 10 s on one section).
 *
 * BargingLock keeps the lock in a word of its own. What it keeps of the 360's section, and what not:
 *  - Exclusion, as before: one owner (state_ is not 0), acquire on every way in, release on every way out.
 *  - Recursion, TryEnter and the guest's owner / recursion words: the caller's (xboxkrnl_rtl.cpp), as before.
 *  - No starvation, with a bound: a thread still waiting after kStarveNs draws a ticket; from then on every release
 *    hands the lock to the first ticket in line, whatever else runs, so it waits for the tickets before it only.
 *  - Not the order of arrival within the first kStarveNs: a running thread may take a free lock before a thread that
 *    slept for it. A game that uses a section to take turns would see that, so the sections are named by a key and none
 *    is by default.
 *
 * The words: state_ 0 free, 1 held, 2 held and a thread may sleep on it. tickets_ are drawn, granted_ counts the
 * tickets served: ticket t owns the lock once granted_ > t. Only the owner raises granted_, so a grant cannot be made
 * twice, and state_ stays held (never 0) from the grant to the ticket's own release: nobody else can take it.
 * A thread with a ticket that finds the lock free (a release that looked before the ticket was drawn) has the lock out
 * of turn: it hands it to the first ticket, which may be its own.
 * Every sleep has a time limit, so a wake that comes between a thread's look and its sleep costs a millisecond, not a
 * hang (the model test: only a ticket drawn during a release can need it, with the lock free).
 *
 * Os: static bool WaitIfEqual(std::atomic<uint32_t>*, uint32_t value, int64_t ns); static void Wake(std::atomic<
 * uint32_t>*, int32_t count) (-1: all); static int64_t NowNs(); static void Relax().
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

#include <rex/thread/hand_over_numbers.h>  // port 1913

namespace rex::system {

template <class Os>
class alignas(16) BargingLock {
 public:
  static constexpr int64_t kSpinNs = 5'000;         // the holds are tens of microseconds
  static constexpr int64_t kStarveNs = 1'000'000;   // a waiter's age when it draws a ticket
  static constexpr int64_t kRecheckNs = 1'000'000;  // a ticket's sleep between two looks

  bool TryEnter() {
    uint32_t free = 0;
    return state_.compare_exchange_strong(free, 1, std::memory_order_acquire, std::memory_order_relaxed);
  }

  // After a TryEnter that failed. Returns once the lock is the caller's.
  void EnterContended() {
    const int64_t start = Os::NowNs();
    do {
      if (state_.load(std::memory_order_relaxed) == 0 && TryEnter()) return;
      Os::Relax();
    } while (Os::NowNs() - start < kSpinNs);
    bool queued = false;
    uint32_t ticket = 0;
    for (;;) {
      const uint32_t granted = granted_.load(std::memory_order_acquire);
      if (queued && int32_t(granted - ticket) > 0) return;  // handed to this ticket (state_ stayed held)
      if (state_.exchange(2, std::memory_order_acq_rel) == 0) {
        if (!queued) return;
        HandOver();  // out of turn: to the first ticket, maybe this one (seen above at the next look)
        continue;
      }
      if (queued) {
        Os::WaitIfEqual(&granted_, granted, kRecheckNs);
        continue;
      }
      const int64_t age = Os::NowNs() - start;
      if (age >= kStarveNs) {
        ticket = tickets_.fetch_add(1, std::memory_order_acq_rel);
        queued = true;
      } else {
        Os::WaitIfEqual(&state_, 2, kStarveNs - age);
      }
    }
  }

  // The owner lets go.
  void Leave() {
    if (Tickets()) {
      HandOver();
      return;
    }
    if (state_.exchange(0, std::memory_order_acq_rel) == 2) {
      Os::Wake(&state_, 1);
      // A ticket drawn since the look above marked state_ before it slept on granted_ (the 2 read here), so it is
      // visible now: let it look at the free lock instead of sleeping its millisecond out.
      if (Tickets()) Os::Wake(&granted_, -1);
    }
  }

  // The section was initialised (again): free, nobody waits.
  void Reset() {
    granted_.store(tickets_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    state_.store(0, std::memory_order_release);
  }

  bool Held() const { return state_.load(std::memory_order_relaxed) != 0; }

 private:
  template <class>
  friend class BargingTable;

  bool Tickets() const {
    return tickets_.load(std::memory_order_acquire) != granted_.load(std::memory_order_relaxed);
  }
  // The caller holds the lock and a ticket waits. 2: threads may still sleep on state_, the next release looks.
  void HandOver() {
    state_.store(2, std::memory_order_relaxed);
    granted_.fetch_add(1, std::memory_order_release);
    Os::Wake(&granted_, -1);  // all: which of them holds the first ticket is not known here (rarely more than one)
  }

  std::atomic<uint32_t> state_{0};
  std::atomic<uint32_t> tickets_{0};
  std::atomic<uint32_t> granted_{0};
  std::atomic<uint32_t> address_{0};  // the table's: the section's guest address
};

// The named sections. "" none, "82001234,0x82005678" up to kListed guest addresses, "*" every section of the game (in a
// table of kAll places filled as they are met, never emptied: a section that finds no place keeps the kernel's hand-over
// for ever, so a section never changes its kind of lock while it is held).
template <class Os>
class BargingTable {
 public:
  using Lock = BargingLock<Os>;
  static constexpr uint32_t kListed = 16;
  static constexpr uint32_t kAll = 4096;    // a power of two
  static constexpr uint32_t kProbe = 16;

  // Once, before the first Find. Returns the items it could not read (or had no room for).
  uint32_t Configure(std::string_view list) {
    uint32_t bad = 0;
    count_ = 0;
    all_ = false;
    while (!list.empty()) {
      const size_t comma = list.find(',');
      std::string_view item = list.substr(0, comma);
      list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
      while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
      while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1);
      if (item.empty()) continue;
      if (item == "*") {
        all_ = true;
        continue;
      }
      uint32_t address = 0;
      if (!ParseHex(item, address) || count_ >= kListed)
        ++bad;
      else
        listed_[count_++].address_.store(address, std::memory_order_relaxed);
    }
    if (all_ && !table_) table_ = std::make_unique<Lock[]>(kAll);
    return bad;
  }

  bool Any() const { return all_ || count_ != 0; }
  uint32_t Listed() const { return count_; }
  bool All() const { return all_; }

  // The section's lock; null: the kernel's hand-over, as before.
  Lock* Find(uint32_t address) {
    if (!address) return nullptr;
    for (uint32_t i = 0; i < count_; ++i)
      if (listed_[i].address_.load(std::memory_order_relaxed) == address) return &listed_[i];
    if (!all_) return nullptr;
    const uint32_t first = (address >> 2) * 2654435769u >> 20;
    static_assert(kAll == 1u << 12);
    for (uint32_t i = 0; i < kProbe; ++i) {
      Lock& lock = table_[(first + i) & (kAll - 1)];
      uint32_t there = lock.address_.load(std::memory_order_relaxed);
      if (there == address) return &lock;
      if (there == 0 && lock.address_.compare_exchange_strong(there, address, std::memory_order_relaxed)) return &lock;
      if (there == address) return &lock;  // another thread met the same section now
    }
    return nullptr;
  }

  static bool ParseHex(std::string_view s, uint32_t& out) {
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.remove_prefix(2);
    if (s.empty() || s.size() > 8) return false;
    uint32_t v = 0;
    for (const char c : s) {
      const uint32_t d = c >= '0' && c <= '9'   ? uint32_t(c - '0')
                         : c >= 'a' && c <= 'f' ? uint32_t(c - 'a' + 10)
                         : c >= 'A' && c <= 'F' ? uint32_t(c - 'A' + 10)
                                                : 16u;
      if (d > 15) return false;
      v = v << 4 | d;
    }
    out = v;
    return v != 0;
  }

 private:
  Lock listed_[kListed];
  uint32_t count_ = 0;
  bool all_ = false;
  std::unique_ptr<Lock[]> table_;
};

// How long a section's lock belongs to threads that are not running yet: from the release that hands it over to the
// moment the woken thread has it. A section that loses much of a window this way has a convoy, whatever its holds are.
// Called on the blocking path only; the numbers of one section are written by its owner of the moment (Handed before the
// wake, Taken after it), those of two sections that share a place are lost, which costs a line of the log at most.
class HandOverMeter {
 public:
  static constexpr uint32_t kPlaces = 64;
  using Numbers = rex::thread::HandOverNumbers;  // (port 1913)
  static constexpr int64_t kWindowNs = Numbers::kWindowNs;
  static constexpr int64_t kConvoyNs = Numbers::kConvoyNs;  // in one window
  static constexpr uint32_t kConvoyCount = Numbers::kConvoyCount;
  using Report = rex::thread::HandOverReport;

  void Handed(uint32_t key, int64_t now) {
    Place& p = At(key);
    if (p.key.load(std::memory_order_relaxed) != key) {
      p.key.store(key, std::memory_order_relaxed);
      p.numbers.told.store(false, std::memory_order_relaxed);
      p.numbers.Open(now);
    }
    p.numbers.Handed(now);
  }

  // True once for each section met with a convoy: `out` says what the window showed.
  bool Taken(uint32_t key, int64_t now, Report& out) {
    Place& p = At(key);
    if (p.key.load(std::memory_order_relaxed) != key) return false;
    return p.numbers.Taken(now, out);
  }

 private:
  struct alignas(64) Place {  // (port 1674: on one cache line, not across two)
    Numbers numbers;
    std::atomic<uint32_t> key{0};
  };
  Place& At(uint32_t key) { return places_[(key >> 2) * 2654435769u >> 26]; }
  static_assert(kPlaces == 1u << 6);
  Place places_[kPlaces];
};

}  // namespace rex::system
