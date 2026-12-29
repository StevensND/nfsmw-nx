/**
 * @file    gpu/backend/video_internal.h
 * @brief   Frame-ring helpers shared by video.cpp and present.cpp.
 *          All require State().mutex to be held.
 */
#pragma once

#include <string>

#include "renut_engine/gpu/backend/video.h"

namespace renut::gpu::detail {

// (Re)builds swapchain framebuffers and per-image present semaphores.
bool BuildSwapChainTargets(VideoState &s);

// Frees everything retired into 'slot' and rewinds its upload ring. Only once
// the slot's fence has been waited.
void DrainSlot(VideoState &s, uint32_t slot);

// Waits every submitted slot's fence (resize / shutdown).
void WaitAllSubmitted(VideoState &s);

// Ends and submits the open list for the current slot, then moves to the next
// slot, waiting its fence and draining it.
void SubmitAndAdvance(VideoState &s, plume::RenderCommandSemaphore *wait,
                      plume::RenderCommandSemaphore *signal);

// Completes draw work recorded ahead of its data (draw.cpp) and closes any
// open render pass state before the list is ended.
void FinishRecordingLocked(VideoState &s);

// Submits the open list, waits for the GPU to finish it and opens a new list
// in the same slot: for results the CPU needs before recording goes on.
void SubmitAndWaitLocked(VideoState &s);
// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-11-08, build 283): submits the open list with 'fence' and opens the slot's
// next kick list, without waiting: the caller waits for 'fence' when it needs the results (NFSMW's occlusion queries and
// resolved reads). Returns false when it waited instead (no list open, no fence, or no kick list left: SubmitAndWaitLocked).
bool SubmitPrefixLocked(VideoState &s, plume::RenderCommandFence *fence);

// Waits for a slot's submitted list, if it has one (its fence is waited only
// once), ahead of the slot's reuse.
void WaitSlotLocked(VideoState &s, uint32_t slot);
// banjo-nx (2026-11-21, item 5): whether the slot's last submit was the command stage's (banjo_deko3d_stage_submit).
bool SubmitWasStaged(uint32_t slot);
// LSFG GPU round (2026-12-17): whether the open list's end and submit will be the command stage's (a call that must
// come before that submit is then a StageCall).
bool StageSubmitPlanned(VideoState &s);
// pgr4-nx (2026-12-05, A/B 253's fix): waits until the command stage has made the last kick submit handed to it
// (StageKickCall), before the render thread uses the queue itself (the swap chain's acquire: dkQueueAcquireImage).
void WaitStagedKicksLocked();

// banjo-nx (2026-10-20, input latency, banjo_deko3d_latency_trim): after the frame's present, holds the render thread
// until the GPU has finished all but the frame's last part (video.cpp); its 10 s report line (empty when off).
void LatencyTrimLocked(VideoState &s);
std::string LatencyTrimReport();  // atomics: any thread

// Once a slot's lists have finished: writes the results of its memexport
// draws to guest memory (draw.cpp).
void CompleteMemExportsLocked(uint32_t slot);
// Port 1255 (renut_readback_early): its resolve readbacks alone (CompleteMemExportsLocked does them too, when still there), and
// whether it has any (draw.cpp).
void CompleteResolveReadbacksLocked(uint32_t slot);
bool ResolveReadbacksWaitingLocked(uint32_t slot);
// ssasr-nx (2026-12-01, ssasr_present_compute_check; backend/present.cpp): the slot's frame has run: its check compared.
void CompletePresentCheckLocked(VideoState &s, uint32_t slot);

// Once a slot's lists have finished: the cached vertex and index copies freed
// while it recorded can be reused (draw.cpp).
void ReleaseCacheCopiesLocked(uint32_t slot);

// A new descriptor set for stream_convert_cs (its buffers unset).
std::unique_ptr<plume::RenderDescriptorSet> CreateStreamConvertSet(VideoState &s);
// sasrt-nx (2026-11-08): a new descriptor set for fetch_copy_cs (its buffers unset).
std::unique_ptr<plume::RenderDescriptorSet> CreateFetchCopySet(VideoState &s);
std::unique_ptr<plume::RenderDescriptorSet> CreateGuestUntileSet(VideoState &s);  // port 1187: guest_untile_cs's
// A new descriptor set for target_readback_cs's words buffer (unset).
std::unique_ptr<plume::RenderDescriptorSet> CreateTargetReadbackSet(VideoState &s);
// Right after the current list begins / before it ends: its GPU timestamps.
void BeginListTiming(VideoState &s);
void EndListTiming(VideoState &s, bool last_in_frame);

} // namespace renut::gpu::detail
