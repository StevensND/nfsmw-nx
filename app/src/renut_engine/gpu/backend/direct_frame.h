// Port 1821 (2026-12-27; renut_direct_wait_outside, A/B 1240): the end of a frame in the direct mode (renut_direct), where the thread that swaps
// makes the present itself.
//
// Most of that present is a wait: for the image the display gives back at its next refresh (Katamari's hub: 12.6 ms of a frame of 16.7).
// It stood in the middle of the present's item, so with the renderer's turn and State().mutex taken: every other thread of the game that
// pushed work left it behind a sleeping thread, and one that needs its work done, or the lock, slept as long. The Swap makes the same wait
// before it takes the turn now (Video::WaitForDisplay), and the present finds its image there.
//
// And the frame's slack, which says by how much the next frame's first look at the pad may come later (banjo_late_input). It was the Swap's
// wait for the render thread; with none there is no such wait, so it read zero and the pad was read as early as possible, the longest way from
// the picture. The slack is what the Swap's thread waited: before the present, in it (the image, the GPU's older frame), and for another
// thread that made the present for it.
//
// Pure: tools/tests/direct_frame_test.py.
#pragma once

#include <chrono>
#include <cstdint>

namespace renut::gpu::direct {

struct FrameWaits {
  using Duration = std::chrono::steady_clock::duration;
  Duration before{};  // the Swap's thread, for the display, before the present
  Duration inside{};  // whoever made the present, in its item
  uintptr_t by = 0;   // that thread

  // The Swap's thread 'me', behind its push; 'after': what it waited then for the frame to be done (in which another thread made the present, with
  // its own waits: they are in it).
  Duration Slack(uintptr_t me, Duration after) const { return before + (by == me ? inside : Duration::zero()) + after; }
};

}  // namespace renut::gpu::direct
