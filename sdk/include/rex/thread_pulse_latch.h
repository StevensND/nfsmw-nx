// Port 803 (tekken6-nx 24031519, thread_pulse_latch_names): the rules of a pulse latch, apart from the host event so a test
// can run them. A PulseEvent that finds nobody waiting is remembered and the next wait on the event takes it and returns at
// once (Tekken 6's rain jobs pulse RainCondvar without a lock and wait with no predicate: a pulse that landed before the
// waiter was armed froze them).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rex::thread {

// Hardening: the pending count is capped, so a pulse in a loop with no waiter cannot make the next thousand waits return
// at once. 64 is far above the one or two a real hand-off has.
constexpr uint32_t kPulseLatchMax = 64;

struct PulseLatch {
  bool on = false;
  uint32_t pending = 0;
  uint64_t total = 0;     // pulses latched
  uint64_t consumed = 0;  // waits that took one

  // A pulse found nobody blocked or armed. Returns the running total when it was latched (the hook's report), else 0.
  uint64_t NotePulseWithoutWaiter() {
    if (!on) return 0;
    if (pending < kPulseLatchMax) ++pending;
    return ++total;
  }
  // A wait is about to block. Returns the running consumed total when it takes a latched pulse (return at once), else 0.
  // A zero-timeout poll (Query, Save) never takes one: it only asks.
  uint64_t TakeForWait(bool zero_timeout) {
    if (!on || pending == 0 || zero_timeout) return 0;
    --pending;
    return ++consumed;
  }
};

// "A, B ,C" -> {"A","B","C"}: blanks around a name dropped, empty names left out.
inline std::vector<std::string> ParsePulseLatchNames(std::string_view list) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= list.size()) {
    size_t end = list.find(',', start);
    if (end == std::string_view::npos) end = list.size();
    size_t a = start, b = end;
    while (a < b && (list[a] == ' ' || list[a] == '\t')) ++a;
    while (b > a && (list[b - 1] == ' ' || list[b - 1] == '\t')) --b;
    if (b > a) out.emplace_back(list.substr(a, b - a));
    start = end + 1;
  }
  return out;
}

inline bool PulseLatchListed(const std::vector<std::string>& names, std::string_view name) {
  if (name.empty()) return false;
  for (const auto& n : names)
    if (n == name) return true;
  return false;
}

}  // namespace rex::thread
