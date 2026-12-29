/**
 * Frame latency probe (banjo-nx 2026-10-19, from futari-nx's sdk/include/rex/frame_latency.h, the user's own port):
 * how long a frame takes from the moment the game reads its controller to the moment it is presented. Three moments
 * per frame, all on one steady clock:
 *
 *   input     the game's first controller read after its previous Swap (InputSystem::GetState)
 *   swap      the game's Swap that ends the frame
 *   present   the renderer handed that Swap's image to the display
 *
 * Every function is cheap (a few relaxed atomics) and safe from any thread. Report gives one line of means and
 * maxima since the last report, for the renderer's 10 s report.
 *
 * Late input (banjo-nx): SetFrameReadDelayFunction sets a function the input system calls at the first controller
 * read after each Swap; it returns microseconds to sleep before reading (0: none).
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace rex::latency {

// The game read a controller. Only the first read after a Swap counts (the frame's input).
void NoteInputRead();
// The game's Swap: the frame that began with the last NoteInputRead is complete on the CPU side.
void NoteGuestSwap();
// The renderer presented the image of the guest's `swap`-th Swap (1-based, counted the same way as the Swaps).
void NotePresented(uint64_t swap);
// banjo-nx (2026-10-20): the GPU has finished the image of the guest's `swap`-th Swap (seen now): the report's "input
// -> GPU done", the earliest the display can show the frame (the present above is when it was handed over).
void NoteGpuDone(uint64_t swap);
// The Swaps so far.
uint64_t SwapCount();
// The time (std::chrono::steady_clock nanoseconds) of the first controller read of the frame the 'swap'-th Swap ends;
// 0 when not known (banjo-nx 2026-10-19, latency batch 3: the input -> display measurement).
uint64_t InputTimeOf(uint64_t swap);
// One line: "input -> swap a ms, swap -> present b ms, input -> present c ms; n frames". Empty when no frame
// completed.
std::string Report();

// Late input: the delay before the frame's first controller read (see above).
using FrameReadDelayFunction = uint32_t (*)();
void SetFrameReadDelayFunction(FrameReadDelayFunction fn);
// Called by the input system before every read: sleeps the delay at the first read after a Swap.
void BeforeInputRead();

// Port 1502 (host code round, 2026-12-27): what a controller read and a Swap look at, in one line of the cache. They were
// seven variables in three places, each with its own address to make and its own miss, once a frame each. The game's thread
// that reads and swaps is the one that writes; the renderer reads swaps (SwapCount) as before. (Port 1694: here, for InputRead.)
struct alignas(64) PerFrame {
  std::atomic<FrameReadDelayFunction> delay_fn{nullptr};
  std::atomic<uint64_t> swaps{0};          // the game's Swaps so far
  std::atomic<uint64_t> input_frame{0};    // the frame whose first controller read is recorded
  std::atomic<uint64_t> delayed_frame{0};  // the frame whose first read was delayed (or looked at)
  // kanelynch-nx (2026-12-05): banjo_late_input delays a frame's first controller read and assumes it is on the thread
  // that swaps (Sonic 4 read on a frame thread of its own and ran at a quarter speed). The report says which it is: the
  // frames' first reads on the host thread of the last Swap, and on another. (Port 1502: the thread's id as it is; it was
  // std::hash of it, a call that hashes eight bytes, to compare two ids for being the same.)
  std::atomic<uint64_t> swap_thread{0};
  std::atomic<uint64_t> read_same{0}, read_other{0};
  std::atomic<uint32_t> visits{0}, last_read_us{0};  // port 2041: the reader's visits since the last Swap (NoteReadTime)
};
static_assert(sizeof(PerFrame) == 64);
extern PerFrame g_per_frame;  // (for the runtime's own code: on the PC it is a library)

// Port 1694 (host code round, 2026-12-27): BeforeInputRead and NoteInputRead, of which only a frame's first read does anything: a game
// that asks for four players, or for keys too, asks several times. The others end at this look.
// Port 2041 (rex/late_input_rule.h): when the pad was read last, and how often since the last Swap. Only with a delay to give.
void NoteReadTime();
[[gnu::always_inline]] inline void InputRead() {
  if (g_per_frame.delay_fn.load(std::memory_order_relaxed) != nullptr) NoteReadTime();
  const uint64_t frame = g_per_frame.swaps.load(std::memory_order_relaxed) + 1;
  if (g_per_frame.input_frame.load(std::memory_order_relaxed) == frame &&
      (g_per_frame.delayed_frame.load(std::memory_order_relaxed) == frame ||
       g_per_frame.delay_fn.load(std::memory_order_relaxed) == nullptr)) [[likely]]
    return;
  BeforeInputRead();
  NoteInputRead();
}

}  // namespace rex::latency
