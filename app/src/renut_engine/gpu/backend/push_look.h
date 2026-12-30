/**
 * @file    gpu/backend/push_look.h
 * @brief   The words the game's drawing thread looks at in every draw and that are hardly ever written, on one line.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace renut::gpu {

// The game's callbacks (guest/callbacks.h has their story; port 1637: a part of PushLook's line).
// renut-ultimate (2026-12-18): one line with the first waiting callback's number (A/B 702), so that a hook's look at
// both reads one line.
struct CallbackLine {
  std::atomic<size_t> waiting{0};
  std::atomic<uint64_t> front_seq{UINT64_MAX};
  std::atomic<uint64_t> last_seq{0};  // port 1693: the last number given (LastCallback)
};

namespace render_thread {
// Port 1413 (host code round, 2026-12-27): what a plain draw's push looks at before it goes into the drawing thread's open
// run, in one word: 'usual' says that every switch has the value the usual push is written for, that the ring takes
// pushes and that no before-push hook is set but those whose 'armed' flags are the other three (RefreshPushHot, once a
// frame; taken back at once by whatever changes one of these).
struct alignas(64) PushLook {
  std::atomic<bool> usual{false};
  std::atomic<bool> twin_held{false};    // queued.cpp: a tile twin's capture is held (SetBeforePushHook2)
  std::atomic<bool> clears_held{false};  // queued.cpp: resolve clears are held (SetBeforePushHook3)
  // Port 1582: guest/command_buffers.cpp: a tile's run is held (SetBeforePushHook). Without a flag that hook, once set, sent every
  // later push of a game that replays its command buffers tile by tile the general way and into the hook.
  std::atomic<bool> run_held{false};
  uint32_t run_limit = 12;               // the draws a run takes (renut_ring_draw_runs_12), this frame
  bool count_apart = true;               // port 1654 (render_thread.cpp AppendToOpenRun), but in A/B 1153's half as before
  // Port 1811 (renut_direct): 'usual' for a draw with no render thread: the mode runs, and no before-push hook is set but those whose 'armed'
  // flags are the three above. Made and taken back with 'usual', which stays false in that mode.
  std::atomic<bool> direct{false};
  uint16_t hold = 0;  // port 1823 (renut_direct_batch): so many draws are held before they are run, this frame (0: each at once)
  bool hold_passes = false;  // port 1824 (renut_direct_hold_passes): and clears and resolves with them
  bool hold_release = false; // port 1818 (renut_direct_one_release): a held draw's two locks let go together
  // Port 1871 (renut_direct_one_word): 'direct' and 'hold', and a held plain draw takes the two locks together too (queued.cpp QueuePlainHeld).
  std::atomic<bool> hold_both{false};
  bool no_kick_copies = false;  // port 1888: sasrt_renut_kick_stream_copies is read and off: a kick has no streams to copy (SasrtTakeKickCopies)
  // Port 1637 (host code round 2, 2026-12-27): what else every draw looks at and nearly nobody writes, each on a line of its own before:
  // the drawing thread's key (render_thread.cpp g_ring_run_owner) and the callbacks (guest/callbacks.h g_callback_line). Between two
  // draws the game's code has the first cache to itself, so each of those lines was a trip to the second one or further.
  std::atomic<uintptr_t> run_owner{0};
  CallbackLine callbacks;
};
static_assert(sizeof(PushLook) == 64);
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
extern PushLook g_push_look;
// 'usual', and nothing held.
[[gnu::always_inline]] inline bool UsualPush(const PushLook &look) {
#if defined(__aarch64__) && defined(__GNUC__)  // (the four flags in one load, little-endian)
  static_assert(sizeof(std::atomic<bool>) == 1);
  typedef uint32_t __attribute__((may_alias)) FourFlags;
  return *reinterpret_cast<const volatile FourFlags *>(&look) == 1u;
#else
  return look.usual.load(std::memory_order_relaxed) && !look.twin_held.load(std::memory_order_relaxed) &&
         !look.clears_held.load(std::memory_order_relaxed) && !look.run_held.load(std::memory_order_relaxed);
#endif
}
// Nothing is held back by one of the three hooks (port 1871: apart from 'direct').
[[gnu::always_inline]] inline bool NothingHeldBack(const PushLook &look) {
#if defined(__aarch64__) && defined(__GNUC__)
  typedef uint32_t __attribute__((may_alias)) FourFlags;
  return !(*reinterpret_cast<const volatile FourFlags *>(&look) & 0xFFFFFF00u);
#else
  return !look.twin_held.load(std::memory_order_relaxed) && !look.clears_held.load(std::memory_order_relaxed) &&
         !look.run_held.load(std::memory_order_relaxed);
#endif
}
// Port 1811: 'direct', and nothing held: a draw has nothing to do before it takes the turn (render_thread.h BeforeDirect).
[[gnu::always_inline]] inline bool UsualDirect(const PushLook &look) {
  if (!NothingHeldBack(look)) [[unlikely]]
    return false;
  return look.direct.load(std::memory_order_relaxed);
}
}  // namespace render_thread

// (a name for its place, no pointer that is loaded)
inline constexpr CallbackLine &g_callback_line = render_thread::g_push_look.callbacks;

}  // namespace renut::gpu
