/**
 * @file    gpu/backend/gpu_profile.h
 * @brief   Where the GPU's time goes, by kind of work (renut_gpu_profile).
 *
 * With renut_gpu_profile above 0, each frame's command lists write a
 * timestamp whenever the work changes kind (draws into another target, a
 * resolve, a depth resolve, host mip levels, present); once the frame's fence
 * has passed, the spans between them are added to their kind, and every
 * renut_gpu_profile seconds the log lists the kinds by GPU milliseconds per
 * frame. Off, it records nothing. All functions run on the render thread with
 * State().mutex held.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

#include "renut_engine/gpu/render/pass_state.h"  // port 1628

namespace renut::gpu {
struct VideoState;
}

namespace renut::gpu::gpu_profile {

// The id of a kind of work, by name.
uint32_t Label(std::string_view name);

// banjo-nx (package 28b): a label's name, and a draw counted for the label it is drawn under (the report's draws a
// frame; banjo_renut_diag_gpu_shaders).
std::string_view Name(uint32_t label);

// A command list of the frame begins or ends (BeginListTiming,
// EndListTiming).
void BeginList(VideoState &s);

// The slot's frame has finished on the GPU (its fence was waited).
void Collect(VideoState &s, uint32_t slot);

// banjo-nx (2026-10-19, render-thread proposal 7): whether the frame being recorded is timed (set by BeginList): labels
// are worked out only for timed frames (with the per-shader breakdown, one frame in four).
inline constexpr bool &g_recording_timed = g_pass_state.recording_timed;  // (port 1628: pass_state.h)
inline bool Timed() { return g_recording_timed; }
// Port 1442 (host code round, 2026-12-27): set by BeginList beside it: the frame being recorded counts its draws (the
// profile's frame, or the one-shot capture's, which counts without a query pool too).
extern bool g_recording_counts;

// Work recorded from here on in the open command list is 'label''s. Port 1442: a frame that is not timed (every frame with
// renut_gpu_profile at 0) is one test here, no longer a call that looks its slot up; BeginList sets the flag to the
// slot's 'active', and a list is open only between it and EndList.
void MarkTimed(VideoState &s, uint32_t label);
[[gnu::always_inline]] inline void Mark(VideoState &s, uint32_t label) {
  if (g_recording_timed) [[unlikely]]
    MarkTimed(s, label);
}
// Port 1442: a place's own label by a name that is always the same: made at the place's first timed frame. A
// 'static const uint32_t k = Label("...")' is a guard's acquire load at every pass, timed or not, with the making of the text and
// the guard's calls in the function; this is nothing before Mark's one test.
struct SiteLabel {
  std::string_view name;
  mutable uint32_t id = UINT32_MAX;  // the render thread's (as Label's table is)
  constexpr explicit SiteLabel(std::string_view text) : name(text) {}
};
void MarkTimed(VideoState &s, const SiteLabel &label);
[[gnu::always_inline]] inline void Mark(VideoState &s, const SiteLabel &label) {
  if (g_recording_timed) [[unlikely]]
    MarkTimed(s, label);
}
// Port 1442 (idea 6460): a list that is neither timed nor counted has nothing to end (BeginList set both flags for it).
void EndListNow(VideoState &s, bool last_in_frame);
[[gnu::always_inline]] inline void EndList(VideoState &s, bool last_in_frame) {
  if (g_recording_timed || g_recording_counts) [[unlikely]]
    EndListNow(s, last_in_frame);
}
void CountDrawNow(VideoState &s, uint32_t label);
[[gnu::always_inline]] inline void CountDraw(VideoState &s, uint32_t label) {
  if (g_recording_counts) [[unlikely]]
    CountDrawNow(s, label);
}

// One-shot single-frame GPU & draw/pass/resolve/barrier capture (trigger from GameMenuDialog).
void RequestFrameDiagCapture();
std::string FrameDiagStatus();

inline constexpr std::atomic<bool> &g_frame_diag_recording = g_pass_state.frame_diag_recording;
inline bool FrameDiagActive() {
  return g_frame_diag_recording.load(std::memory_order_relaxed);
}
void FrameDiagNoteEvent(std::string_view line);
uint32_t FrameDiagNextDrawOrdinal();

} // namespace renut::gpu::gpu_profile
