/**
 * @file    gpu/render/gpu_untile.cpp
 * @brief   Port 1187: see gpu_untile.h.
 */
#include "renut_engine/gpu/render/gpu_untile.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>

#include <rex/cvar.h>
#include <rex/latched_switch.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/backend/video_internal.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/draw.h"

// Port 1187 (mf2_nx, MasaGratoR, 2026-11-05: its textures.cpp Upload, draw.cpp UntileFromGuestLocked and
// stream_convert_cs' texture mode; taken 2026-12-26). The peer's area loads spent 35-48 ms of each burst's 36-69 ms of
// uploads untiling on the CPU; copying the tiled bytes as they are takes about a quarter of that. The base's CPU path is
// faster than the peer's was (ports 171 and 530), so the gain here is not known: off until measured on the console.
// Different from the peer: a shader of its own; the shader reads the upload ring itself (the peer copied the bytes to a
// second buffer first); one wait for all of a texture's levels, not two for each; the copy ends at the last byte the CPU
// would have read; the rows buffer has a budget, past which the CPU untiles, and goes when nothing used it for a while.
REXCVAR_DEFINE_BOOL(renut_gpu_untile, false, "Renut",
                    "Renut's renderer on deko3d: tiled 2D and cube texture levels of 64 KB and more whose blocks are kept "
                    "as they are (4, 8 or 16 bytes) are copied to the GPU still tiled and untiled there by a compute shader "
                    "(guest_untile_cs) instead of by the render thread and its helpers. The same texels. Off: the GPU's "
                    "time during loads is not measured on the console. In-run A/B 1008. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_gpu_untile_mb, 32, "Renut",
                     "renut_gpu_untile: the largest size (MB) of each frame slot's buffer of untiled rows; levels past it "
                     "in a frame are untiled by the CPU. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_gpu_untile_verify, false, "Renut/Diagnostics",
                    "renut_gpu_untile: each level is untiled by the CPU too and the GPU's rows compared with it (slow). A "
                    "level the game writes during its upload can differ. Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {
namespace {

struct Check {
  uint64_t offset;
  uint32_t row_pitch, row_bytes, row_count;
  std::vector<uint8_t> expected;
};
std::vector<Check> g_checks[kFramesInFlight];
constexpr uint32_t kIdleDrains = 600;  // frames of a slot without a level before its buffer goes

struct Stats {
  uint64_t levels = 0, bytes = 0, copy_ns = 0, no_room = 0, checked = 0, wrong = 0;
  uint32_t drains = 0;
} g_stats;

}  // namespace

bool GpuUntileKeyOn() {
  static std::atomic<int8_t> slot{0};
  return ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(renut_gpu_untile)); });
}

bool GpuUntileVerifyOn() {
  static std::atomic<int8_t> slot{0};
  return ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(renut_gpu_untile_verify)); });
}

bool GpuUntileOnLocked() {
  return GpuUntileKeyOn() && banjo::renut_gpu::g_ab_off_plain != 1008 && IsDeko3D() && State().guest_untile_pipeline &&
         State().command_list;
}

bool GpuUntileRoomLocked(uint64_t bytes, plume::RenderBufferReference &rows) {
  static std::atomic<int64_t> cap_slot{std::numeric_limits<int64_t>::min()};
  const int64_t cap_mb = ::rex::LatchedInt(cap_slot, [] { return int64_t(REXCVAR_GET(renut_gpu_untile_mb)); });
  auto &s = State();
  std::unique_ptr<plume::RenderBuffer> &buffer = s.guest_untile_rows[s.frame];
  uint64_t &have = s.guest_untile_rows_bytes[s.frame], &used = s.guest_untile_rows_used[s.frame];
  const uint64_t need = (bytes + 511) & ~uint64_t(511);
  const uint64_t size =
      GpuUntileBufferSize(buffer ? have : 0, buffer ? used : 0, need, uint64_t(std::clamp<int64_t>(cap_mb, 0, 256)) << 20);
  if (!size) {
    ++g_stats.no_room;
    return false;
  }
  if (!buffer || size != have) {
    if (!g_checks[s.frame].empty())
      return false;  // (the verify's offsets are the old buffer's: the CPU until the slot's next frame)
    if (buffer)
      Video::RetireLocked(std::move(buffer));  // the frame's earlier levels are copied from it
    buffer = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(size, StorageBufferFlags()));
    have = buffer ? size : 0;
    used = 0;
    if (!buffer) {
      ++g_stats.no_room;
      return false;
    }
    buffer->setName("renut untiled rows");
  }
  rows = plume::RenderBufferReference(buffer.get(), used);
  used += need;
  return true;
}

void GpuUntileBeginLocked() {
  auto &s = State();
  static const uint32_t kProfileLabel = gpu_profile::Label("texture untile");
  gpu_profile::Mark(s, kProfileLabel);
  // The rows this frame wrote before, and the caches the last frame's use of the upload memory left lines in.
  s.command_list->barriers(plume::RenderBarrierStage::COMPUTE,
                           plume::RenderBufferBarrier(s.guest_untile_rows[s.frame].get(), plume::RenderBufferAccess::WRITE));
}

bool GpuUntileDispatchLocked(const GpuUntileLevel &level, uint32_t endian, uint32_t row_pitch,
                             const plume::RenderBufferReference &raw, const plume::RenderBufferReference &rows) {
  auto &s = State();
  if (!raw.ref || !rows.ref || (raw.offset | rows.offset | row_pitch) & 3 || raw.offset > UINT32_MAX - kGpuUntileMaxBytes ||
      rows.offset > UINT32_MAX - kGpuUntileMaxBytes)
    return false;
  // A set for each pair of buffers (the ring has several chunks): replaced, never rewritten (earlier dispatches use it).
  std::unique_ptr<plume::RenderDescriptorSet> &set = s.guest_untile_set[s.frame];
  const plume::RenderBuffer *buffers[2] = {raw.ref, rows.ref};
  if (!set || std::memcmp(buffers, s.guest_untile_set_buffers[s.frame], sizeof(buffers)) != 0) {
    if (set)
      Video::RetireLocked(std::move(set));
    set = detail::CreateGuestUntileSet(s);
    if (!set)
      return false;
    for (uint32_t i = 0; i < 2; ++i)
      set->setBuffer(i, const_cast<plume::RenderBuffer *>(buffers[i]));
    std::memcpy(s.guest_untile_set_buffers[s.frame], buffers, sizeof(buffers));
  }
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setComputePipelineLayout(s.guest_untile_layout.get());
  cmd->setPipeline(s.guest_untile_pipeline.get());
  cmd->setComputeDescriptorSet(set.get(), 0);
  GuestUntilePush push{};
  push.source_offset = uint32_t(raw.offset);
  push.dest_offset = uint32_t(rows.offset);
  push.blocks_w = level.blocks_w;
  push.blocks_h = level.blocks_h;
  push.pitch_blocks = level.pitch_blocks;
  push.origin = level.x_blocks | level.y_blocks << 16;
  push.row_pitch = row_pitch;
  push.format = (endian & 3u) | level.log2_block_bytes << 8;
  cmd->setComputePushConstants(0, &push, 0, sizeof(push));
  cmd->dispatch((level.blocks_w + 7) / 8, (level.blocks_h + 7) / 8, 1);
  return true;
}

void GpuUntileEndLocked() {
  auto &s = State();
  // The copies into the image wait for the rows (deko3d: a full barrier, the copy engine reads them).
  s.command_list->barriers(plume::RenderBarrierStage::COPY,
                           plume::RenderBufferBarrier(s.guest_untile_rows[s.frame].get(), plume::RenderBufferAccess::READ));
  ForgetBoundGraphicsStateLocked();  // the compute pipeline replaced the graphics one
}

void GpuUntileCheckLocked(const plume::RenderBufferReference &rows, uint32_t row_pitch, uint32_t row_bytes,
                          uint32_t row_count, std::vector<uint8_t> &&expected) {
  auto &s = State();
  std::unique_ptr<plume::RenderBuffer> &readback = s.guest_untile_readback[s.frame];
  const uint64_t bytes = uint64_t(row_pitch) * row_count;
  if (expected.size() < bytes || rows.ref != s.guest_untile_rows[s.frame].get() ||
      rows.offset + bytes > s.guest_untile_rows_bytes[s.frame])
    return;  // (a level whose buffer a later, larger one of the texture replaced: not checked)
  if (!readback || s.guest_untile_readback_bytes[s.frame] < s.guest_untile_rows_bytes[s.frame]) {
    if (readback)
      Video::RetireLocked(std::move(readback));  // (no check is pending: the rows buffer is new)
    s.guest_untile_readback_bytes[s.frame] = s.guest_untile_rows_bytes[s.frame];
    readback = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(s.guest_untile_rows_bytes[s.frame]));
    if (!readback) {
      s.guest_untile_readback_bytes[s.frame] = 0;
      return;
    }
  }
  s.command_list->copyBufferRegion(plume::RenderBufferReference(readback.get(), rows.offset), rows, bytes);
  g_checks[s.frame].push_back({rows.offset, row_pitch, row_bytes, row_count, std::move(expected)});
}

void GpuUntileCountLocked(uint64_t raw_bytes, uint64_t copy_ns) {
  ++g_stats.levels;
  g_stats.bytes += raw_bytes;
  g_stats.copy_ns += copy_ns;
}

void GpuUntileSlotDoneLocked(uint32_t slot) {
  if (!GpuUntileKeyOn() || slot >= kFramesInFlight) [[likely]]
    return;
  auto &s = State();
  if (!g_checks[slot].empty()) {
    const plume::RenderRange all(0, s.guest_untile_readback_bytes[slot]);
    const auto *got =
        s.guest_untile_readback[slot] ? static_cast<const uint8_t *>(s.guest_untile_readback[slot]->map(0, &all)) : nullptr;
    for (const Check &c : g_checks[slot]) {
      if (!got)
        break;
      ++g_stats.checked;
      for (uint32_t y = 0; y < c.row_count; ++y) {
        const uint8_t *want = c.expected.data() + size_t(y) * c.row_pitch;
        const uint8_t *have = got + c.offset + size_t(y) * c.row_pitch;
        if (std::memcmp(want, have, c.row_bytes) == 0)
          continue;
        uint32_t at = 0;
        while (at < c.row_bytes && want[at] == have[at])
          ++at;
        if (++g_stats.wrong <= 16)
          RGPU_WARN("[untile] renut_gpu_untile_verify: a level of {} rows of {} bytes differs from row {}, byte {}: {:02X}, "
                    "the CPU's {:02X}",
                    c.row_count, c.row_bytes, y, at, have[at], want[at]);
        break;
      }
    }
    if (got)
      s.guest_untile_readback[slot]->unmap(0, nullptr);
    g_checks[slot].clear();
  }
  uint32_t &idle = s.guest_untile_idle[slot];
  idle = s.guest_untile_rows_used[slot] ? 0 : idle + 1;
  s.guest_untile_rows_used[slot] = 0;
  if (idle >= kIdleDrains && s.guest_untile_rows[slot]) {
    // The slot's work is done: nothing reads them any more.
    s.guest_untile_set[slot].reset();
    std::memset(s.guest_untile_set_buffers[slot], 0, sizeof(s.guest_untile_set_buffers[slot]));
    s.guest_untile_rows[slot].reset();
    s.guest_untile_rows_bytes[slot] = 0;
    s.guest_untile_readback[slot].reset();
    s.guest_untile_readback_bytes[slot] = 0;
  }
  if (++g_stats.drains >= 600) {
    if (g_stats.levels || g_stats.no_room)
      RGPU_INFO("[untile] renut_gpu_untile: {} levels, {:.1f} MB copied tiled in {:.2f} ms ({} without room, by the CPU); "
                "checked {}, {} different, in 600 frames",
                g_stats.levels, double(g_stats.bytes) / 1048576.0, double(g_stats.copy_ns) / 1e6, g_stats.no_room,
                g_stats.checked, g_stats.wrong);
    g_stats = {};
  }
}

}  // namespace renut::gpu
