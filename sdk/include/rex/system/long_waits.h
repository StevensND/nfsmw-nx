/**
 * @file    rex/system/long_waits.h
 * @brief   Port 1315 (PES18-NX's pes18_stall_notes, JohnJames29, 2026-12-25; here on port 1185's wait notes): the waits that a late frame is
 *          made of: who waited, on what, from which guest code, and who set it. For frames that come late while no thread is busy.
 *
 * The threads add each wait that took long when it ends; the swapping thread asks for those that ended inside a late frame and cover a
 * third of it or more. No REX headers here: tools/tests/long_waits_test.cpp.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

namespace rex::system::waitreg {

struct LongWait {
  uint64_t start_ns = 0, end_ns = 0;
  uint32_t thread = 0;      // the host thread (WaitView::host_thread's kind)
  uint32_t guest[3] = {};   // the guest LR and two callers above it (0: not a guest thread)
  uint32_t handle = 0;      // the (first) object's handle (0: a stretch of the host's own)
  uint32_t setter = 0, set_lr = 0;  // the host thread and guest LR of the object's last set, when that came after the wait began
  const char* what = nullptr;       // a literal; null: "wait" (port 1928: a null keeps the 14 KB of a LongWaits out of the program's file)
  char name[24] = {};               // the waiting thread's name
};

class LongWaits {
 public:
  static constexpr uint32_t kMax = 128, kNames = 128;

  void Add(const LongWait& w) {
    std::lock_guard lock(mutex_);
    waits_[added_++ % kMax] = w;
    uint32_t at = 0;
    while (at < named_ && names_[at].thread != w.thread) ++at;
    if (at == named_) {
      if (named_ == kNames) return;
      ++named_;
    }
    names_[at].thread = w.thread;
    std::snprintf(names_[at].name, sizeof(names_[at].name), "%s", w.name);
  }

  // The waits that ended in (from_ns, to_ns] and cover a third of it or more, in the order they ended, one after another:
  // " | main: 41 ms to 3 ms before the end, wait h12345678 set by t2F (loader) lr 82001234, from 82005678 <- ... <- ...".
  std::string Describe(uint64_t from_ns, uint64_t to_ns) const {
    std::string out;
    if (to_ns <= from_ns) return out;
    std::lock_guard lock(mutex_);
    for (uint32_t n = std::min(added_, kMax), i = added_ - n; n; --n, ++i) {
      const LongWait& w = waits_[i % kMax];
      if (w.end_ns <= from_ns || w.end_ns > to_ns) continue;
      if (w.end_ns - std::max(std::min(w.start_ns, w.end_ns), from_ns) < (to_ns - from_ns) / 3) continue;
      char part[160];
      std::snprintf(part, sizeof(part), " | %s (t%X): %.0f ms to %.0f ms before the end, %s", w.name[0] ? w.name : "?", w.thread,
                    double(w.end_ns - w.start_ns) * 1e-6, double(to_ns - w.end_ns) * 1e-6, w.what ? w.what : "wait");
      out += part;
      if (w.handle) {
        std::snprintf(part, sizeof(part), " h%08X", w.handle);
        out += part;
      }
      if (w.setter) {
        std::snprintf(part, sizeof(part), " set by t%X (%s) lr %08X", w.setter, NameOf(w.setter), w.set_lr);
        out += part;
      }
      if (w.guest[0]) {
        std::snprintf(part, sizeof(part), ", from %08X <- %08X <- %08X", w.guest[0], w.guest[1], w.guest[2]);
        out += part;
      }
    }
    return out;
  }

 private:
  struct Named {
    uint32_t thread = 0;
    char name[24] = {};
  };
  const char* NameOf(uint32_t thread) const {  // known once that thread had a long wait of its own
    for (uint32_t i = 0; i < named_; ++i)
      if (names_[i].thread == thread && names_[i].name[0]) return names_[i].name;
    return "?";
  }
  mutable std::mutex mutex_;
  LongWait waits_[kMax];
  Named names_[kNames];
  uint32_t added_ = 0, named_ = 0;
};

}  // namespace rex::system::waitreg
