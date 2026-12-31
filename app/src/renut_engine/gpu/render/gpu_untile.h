/**
 * @file    gpu/render/gpu_untile.h
 * @brief   Port 1187 (mf2_nx, MasaGratoR, 2026-12-26; renut_gpu_untile): large tiled levels untiled by the GPU.
 *
 * Upload (textures.cpp) copies such a level's tiled bytes as they are into the upload ring; guest_untile_cs writes them
 * as rows into the slot's rows buffer; the rows are copied into the image as the CPU's would be. All with the renderer's
 * lock held, on the current command list.
 */
#pragma once

#include <cstdint>
#include <vector>

#include <plume_render_interface.h>

#include "renut_engine/gpu/render/gpu_untile_rule.h"

namespace renut::gpu {

// The key, the back end (deko3d) and the pipeline; not in the A/B's off half (1008).
bool GpuUntileOnLocked();
// Whether each level is untiled by the CPU too and compared (renut_gpu_untile_verify).
bool GpuUntileVerifyOn();
// Whether BuildGuestUntilePipeline (backend/video.cpp) makes the pipeline: the key, as it was at start.
bool GpuUntileKeyOn();

// Room for 'bytes' of rows in the slot's rows buffer (its budget: renut_gpu_untile_mb). False: the CPU untiles.
bool GpuUntileRoomLocked(uint64_t bytes, plume::RenderBufferReference &rows);
// A texture's levels: Begin before the first Dispatch, End after the last (its rows may then be copied from).
void GpuUntileBeginLocked();
bool GpuUntileDispatchLocked(const GpuUntileLevel &level, uint32_t endian, uint32_t row_pitch,
                             const plume::RenderBufferReference &raw, const plume::RenderBufferReference &rows);
void GpuUntileEndLocked();
// After End, with the verify on: the rows the CPU made of the same level, compared once the slot's work is done.
void GpuUntileCheckLocked(const plume::RenderBufferReference &rows, uint32_t row_pitch, uint32_t row_bytes,
                          uint32_t row_count, std::vector<uint8_t> &&expected);
void GpuUntileCountLocked(uint64_t raw_bytes, uint64_t copy_ns);

// The GPU has done the slot's work (DrainSlot): its rows buffer is free again.
void GpuUntileSlotDoneLocked(uint32_t slot);

}  // namespace renut::gpu
