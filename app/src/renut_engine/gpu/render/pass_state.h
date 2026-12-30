// Port 1628 (host code speed round, 2026-12-27): what a pass's own work reads of the render thread's counters and flags (its clear,
// its resolve, its bind, the look-ups of its targets), on three lines. They lay on some twenty (render/surfaces.cpp, textures.cpp,
// draw.cpp, fsr3_scene.cpp, backend/gpu_profile.cpp), each fetched from the memory at its first use in a frame and again wherever the
// draws between two passes had pushed it out. The same variables under the same names, written where they were.
#pragma once

#include <atomic>
#include <cstdint>

#include "renut_engine/gpu/render/zcull_clear_rule.h"

namespace renut::gpu {
struct HostSurface;
struct ReadbackClaim;
struct StackHeaderSet;

struct alignas(64) PassState {
  // Written by the draws and the passes; the render thread's alone.
  uint64_t write_seq = 0;         // g_surface_write_seq (surfaces.h)
  uint64_t color_write_last = 0;  // g_blur_color_write_last (surfaces.h)
  uint64_t bind_serial = 0;       // render/draw.cpp BindTargets: one more at each framebuffer change (HostSurface::bound_serial)
  uint64_t clears_whole = 0, clear_repeats = 0, zcull_clears_kept = 0;  // the 10 s line's (render/draw.cpp)
  ZcullKept zcull;                // g_zcull_kept (render/draw.cpp)
  // Seldom written; some of them read by other threads.
  uint64_t lookup_epoch = 1;         // g_lookup_epoch (render/surfaces.cpp)
  uint64_t table_epoch = 1;          // g_sasrt_table_epoch (surfaces.h)
  uint64_t texture_table_epoch = 1;  // g_texture_table_epoch (textures.h)
  uint64_t frames = 1;               // g_sasrt_frames (render/surfaces.cpp)
  uint64_t surface_keys_version = 1; // g_surface_keys_version (render/surfaces.cpp)
  HostSurface *pgr3_pending = nullptr;  // g_pgr3_pending_surface (surfaces.h)
  uint32_t tiling_extent = 0;        // g_tiling_extent (render/surfaces.cpp): tiling_width and _height as SurfaceMemo asks them
  uint32_t depth_restores_held = 0;  // g_depth_restores_held (surfaces.h)
  uint8_t surface_memo_shift = 26;   // g_surface_memo_shift (render/surfaces.cpp)
  int8_t stack_header_mode = 0;      // g_stack_header_mode (surfaces.h)
  bool recording_timed = false;      // gpu_profile::g_recording_timed
  std::atomic<bool> frame_diag_recording{false};  // gpu_profile::g_frame_diag_recording
  bool fsr3_live = false;            // fsr3::g_live
  bool ui_redirects = false;         // g_ui_redirects (render/surfaces.cpp)
  bool texture_fills = false;        // texture data waits to be read before the submission (g_pending_fills, render/textures.cpp)
  // A hand-over's, and a target's look-up behind its memo (GetHostSurfaceSlow).
  uint64_t texture_bind_gen = 1;     // g_texture_bind_gen (textures.h)
  uint64_t targets_version = 1;      // g_targets_version (render/surfaces.cpp)
  uint32_t tiling_width = 0, tiling_height = 0, msaa_latched = 0;  // g_tiling_width, g_tiling_height, g_msaa_latched (the same)
  int8_t surface_trims_any = -1;     // g_surface_trims_any (the same)
  bool resolution_latched = false;   // g_resolution_latched (the same)
  std::atomic<int8_t> draw_log_on{0};  // g_draw_log_on (render/draw.cpp)
  std::atomic<int8_t> scale_ratio_keys{0};  // ScaleRatioKeysOn (textures.h): 0 not read yet, 1 on, -1 off
  std::atomic<bool> pages_read_back{false};  // port 1629: some texture's resolves are copied back to guest memory (LutAliasPage, AliasPageFollowed)
  std::atomic<int8_t> stencil_ok_key{0}, resolve_late{0};  // DepthStencilOkKey, DepthResolveLateOn (render/draw.cpp), as that one
  // Of the queued resolve, clear or draw being played back (backend/queued.cpp), set before it and null after it.
  const StackHeaderSet *replay_stack_headers = nullptr;  // g_replay_stack_headers (surfaces.h)
  const ReadbackClaim *resolve_claim = nullptr;          // SetResolveReadbackClaimLocked (draw.h)
};
static_assert(sizeof(PassState) == 192);
extern PassState g_pass_state;  // render/draw.cpp

}  // namespace renut::gpu
