#pragma once
// Port 1227 (the idea of fh1-nx, KazekiKitten; its title_waits.cpp, 2026-12-26): a game's thread that waits for another one in a
// loop of alertable sleeps of zero, SleepEx(0, TRUE). The host answers those at once, without giving its core away, so the loop
// takes a whole core while the thread it waits for may need that very core. fh1-nx sleeps 200 us at one call site of its game;
// here every thread that calls it again at once, without the game's address.
#include <cstdint>

namespace rex::thread {

class ZeroSleepRule {
 public:
  static constexpr int64_t kAgainUs = 1000;  // sooner than this after the last one: a loop
  static constexpr int64_t kMostUs = 1000;

  // The time to sleep for this one, in us. The first of a loop, or one a frame for its APCs alone, takes none.
  int64_t Sleep(int64_t now_us, int64_t wanted_us) const {
    const bool again = last_end_us_ != 0 && now_us >= last_end_us_ && now_us - last_end_us_ <= kAgainUs;
    if (!again || wanted_us <= 0) return 0;
    return wanted_us < kMostUs ? wanted_us : kMostUs;
  }
  void Done(int64_t now_us) { last_end_us_ = now_us; }

 private:
  int64_t last_end_us_ = 0;
};

}  // namespace rex::thread
