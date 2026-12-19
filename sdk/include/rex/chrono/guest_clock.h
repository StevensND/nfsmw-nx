// renut-ultimate (2026-12-13, game-code idea 169; docs/game-code-ideas.md): the guest's time base read inline.
//
// mftb is REX_QUERY_TIMEBASE(): two calls into the runtime (QueryGuestTickCount, UpdateGuestClock), the register, the
// mark, the base and the scaling. Games time themselves with it at every level (Beautiful Katamari: 3,700 reads a frame
// on the console). This is clock.cpp's fast read (rr6-nx's port 48, with port 57's mark), the same count, in the code that
// asks for it: a pointer and one cache line of shared state, no call. Whatever it does not cover goes to the runtime, which keeps that
// line: another clock source, scaling off, reads counted, a read more than 5 ms after the last mark.
// RENUT_CLOCK_CALL (CMake RENUT_CLOCK_INLINE=OFF): the call, as before.
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/chrono/clock.h>
#include <rex/platform.h>

namespace rex::chrono {

// Guest ticks = guest + (host ticks - host) * num / den.
struct TickBase {
  uint64_t host;
  uint64_t guest;
  uint64_t num;
  uint64_t den;
  uint64_t max_delta;  // the largest host delta whose product with num fits in 64 bits
  uint64_t recip = 0;  // rr6-nx (2026-11-08): floor(2^64 / den) for den >= 2 (DivideByDen); 0: divide
};

// Game-code ideas 238 and 239 (2026-12-14): the inline read's own form of a base, a line for each. On the console the read was
// 1 % of all game threads' time in Beautiful Katamari (2.3 % of its draw thread): a multiply, a high multiply and a multiply
// back to fix the quotient, one after the other, behind an ordered load and two range checks.
//   guest = guest + d * whole + floor(d * part / 2^64), d = host ticks - host,
// with whole = num / den and part = ceil(num % den * 2^64 / den). part is less than one unit too large, so the product's floor is
// floor(d * num / den) while d < 2^64 / den (the error stays under 1 / den, and the fraction of a floor is at most 1 - 1 / den):
// the same count, from two multiplies side by side (tools/tests/guest_clock_line_test.cpp).
// span, the largest d an inline read may answer (0: none), is the one check: a count from before the base is a huge d. It lies in
// the line the pointer leads to, so reading it through the pointer orders it after the line's other words: no load-acquire.
struct alignas(64) GuestClockLine {
  std::atomic<uint64_t> span{0};  // moves on with the mark; the rest never changes once the line is published
  uint64_t host = 0;
  uint64_t guest = 0;
  uint64_t whole = 0;
  uint64_t part = 0;
  uint64_t most = 0;  // what span may never pass

  void Set(const TickBase& base) {
    host = base.host, guest = base.guest, whole = base.num / base.den;
    uint64_t rest = base.num % base.den, q = 0;  // the long division of rest * 2^64 by den (den < 2^63)
    for (int k = 0; k < 64; ++k) {
      rest <<= 1, q <<= 1;
      if (rest >= base.den) rest -= base.den, q |= 1;
    }
    part = q + (rest != 0);
    most = ~uint64_t(0) / base.den - 1;
    if (most > base.max_delta) most = base.max_delta;
    if (base.den >> 63) most = 0;
  }
};
#if REX_PLATFORM_SWITCH
[[gnu::visibility("hidden")]]
#endif
extern std::atomic<const GuestClockLine*> g_guest_clock_line;  // never null

#if defined(__SIZEOF_INT128__)
// The count at host ticks `now`; false: the runtime's to answer.
[[gnu::always_inline]] inline bool GuestClockAt(const GuestClockLine& line, uint64_t now, uint64_t& out) {
  const uint64_t d = now - line.host;
  if (d > line.span.load(std::memory_order_relaxed)) [[unlikely]] return false;
  out = line.guest + d * line.whole + uint64_t((static_cast<unsigned __int128>(d) * line.part) >> 64);
  return true;
}
#endif

#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_CLOCK_CALL)
[[gnu::always_inline]] inline uint64_t ReadGuestClock() {
  uint64_t now;
  __asm__ __volatile__("mrs %0, cntpct_el0" : "=r"(now));
  uint64_t ticks;
  if (GuestClockAt(*g_guest_clock_line.load(std::memory_order_relaxed), now, ticks)) [[likely]] return ticks;
  return Clock::QueryGuestTickCount();
}
#else
[[gnu::always_inline]] inline uint64_t ReadGuestClock() { return Clock::QueryGuestTickCount(); }
#endif

}  // namespace rex::chrono
