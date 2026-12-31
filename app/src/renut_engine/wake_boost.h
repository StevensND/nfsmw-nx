// Port 2045 (brazuca-nx, xsaja, 2026-12-28; its console runs 53 to 56): the thread that makes the frames back on a core as soon as its wait ends.
//
// The game's threads all run at 0x3B, the priority at which Horizon hands a core out in turns of 10 ms. With cores 0 to 2 full, a thread that
// wakes there goes behind the ones that wait for a turn: brazuca-nx's limiter, whose sleeps are never planned over 16.7 ms, took 17 to 38 ms in
// 40 % of its slowest frames. Around the frame's own waits (the limiter, the Swap's wait for a render thread, the wait for the display's next
// image) the thread's priority is raised to renut_wake_priority, and put back at once behind them. A thread that waits takes no core from
// anybody at a higher priority, and the kernel puts a running thread whose priority changes at the front of its new queue: it keeps the core.
// (All the time at 0x3A was worse for one of the peer's threads and better for another: that is switch_thread_priorities' to say.)
//
// 0 (the default) or a number outside an application's range and the audio's and renderer's threads (0x2C to 0x3A): nothing is asked of the
// kernel. Three calls to it a wait otherwise, about a microsecond. A game whose cores are not full gains nothing.
// A/B 1350 (with the key set): the off half not raised.
#pragma once

#include <algorithm>
#include <chrono>

#ifndef RENUT_WAKE_BOOST_TEST  // (the test has the key without the library)
#include <rex/cvar.h>
#endif

REXCVAR_DECLARE(int32_t, renut_wake_priority);  // katamari_keys.cpp

#include "renut_engine/gpu/ab_word.h"  // port 2027: a constant in a build with SSASR_NO_AB

#if defined(__SWITCH__) || defined(RENUT_WAKE_BOOST_TEST)
extern "C" int RexSwitchCurrentThreadPriority(void);  // sdk/src/core/threading_switch.cpp: -1 when the kernel does not say
extern "C" bool RexSwitchSetCurrentThreadPriorityOk(int priority);
#endif

namespace renut {

class WakeBoost {
 public:
  WakeBoost() {
#if defined(__SWITCH__) || defined(RENUT_WAKE_BOOST_TEST)
    static const int wanted = Allowed(REXCVAR_GET(renut_wake_priority));
    if (!wanted || banjo::renut_gpu::g_ab_off_plain == 1350) [[likely]]
      return;
    const int own = RexSwitchCurrentThreadPriority();
    if (own > wanted && RexSwitchSetCurrentThreadPriorityOk(wanted)) {  // (a smaller number is sooner; an own one that is sooner stays)
      own_ = own;
      raised_ = wanted;
    }
#endif
  }
  ~WakeBoost() {
#if defined(__SWITCH__) || defined(RENUT_WAKE_BOOST_TEST)
    // Somebody gave the thread another priority during the wait: that one stays.
    if (own_ >= 0 && RexSwitchCurrentThreadPriority() == raised_)
      RexSwitchSetCurrentThreadPriorityOk(own_);
#endif
  }
  WakeBoost(const WakeBoost &) = delete;
  WakeBoost &operator=(const WakeBoost &) = delete;

  bool Raised() const { return own_ >= 0; }
  // The limiter's last stretch, which it spins with yields: a raised thread's yield hands the core to nobody below it, so it is kept short.
  template <typename Duration>
  Duration Tail(Duration tail) const {
    return Raised() ? std::min<Duration>(tail, std::chrono::duration_cast<Duration>(std::chrono::microseconds(100))) : tail;
  }

  static constexpr int Allowed(int key) { return key >= 0x2C && key <= 0x3A ? key : 0; }

 private:
  int own_ = -1, raised_ = -1;
};

}  // namespace renut
