/**
 * @file    gpu/render/upload_ring.cpp
 */
#include "renut_engine/gpu/render/upload_ring.h"
#include "renut_engine/gpu/render/draw_epochs.h"  // port 1602
#include "renut_engine/gpu/render/upload_ring_sizes.h"  // port 506

#include <rex/cvar.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "renut_engine/gpu/banjo_renut_tuning.h"  // banjo-nx: banjo_renut_memory_policy
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"

#if defined(__SWITCH__)
#include <unistd.h>  // banjo-nx (2026-10-28): sbrk (HeapRoomShort)
extern "C" char *fake_heap_end;  // libnx: the end of the malloc heap
#endif

// Port 1269 (MPayne3-nx, maafeu, 2026-12-26).
REXCVAR_DEFINE_BOOL(renut_cpu_filled_blocks, true, "Renut",
                    "New memory of the upload rings and the vertex copies is not zeroed but for its first and last 64 KB, and "
                    "flushed once: the CPU writes what the GPU reads there, and both use the same memory again and again "
                    "without zeroing it (Max Payne 3: some 13 ms of a new scene's first frame). deko3d only. false: zeroed "
                    "whole, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

plume::RenderBufferDesc CpuFilled(plume::RenderBufferDesc desc) {
  static const bool on = REXCVAR_GET(renut_cpu_filled_blocks);
  desc.cpuFilled = on;
  return desc;
}

namespace {
// banjo-nx (2026-10-28, the console's new area): the heap's room (what sbrk has not handed out) below 256 MB, the rule
// of f7b. Switch only.
bool HeapRoomShort() {
#if defined(__SWITCH__)
  const char *top = static_cast<const char *>(sbrk(0));
  const uint64_t room = (top && fake_heap_end > top) ? uint64_t(fake_heap_end - top) : 0;
  return room < (uint64_t(256) << 20);
#else
  return false;
#endif
}
constexpr uint32_t kShortHeapTrimResets = 30;
// fable2-nx (2026-11-19, the GPU's MMU fault at the page below a chunk): each chunk's first bytes stay unused. A vertex
// shader read its fetch data at a small negative offset from the window (the chunk's start, bound as storage binding
// 15): inside a chunk that reads the bytes before, but the draw whose data was a fresh chunk's first allocation read
// the page below the chunk, which nothing maps: MMU fault, the queue lost (deko3d.log, 2026-11-19 22:12: the fault at
// 0x5_499BF000, the window of the first unfinished draw at 0x5_499C0000).
constexpr uint64_t kChunkGuard = 64ull << 10;
}  // namespace

bool UploadRing::Init(plume::RenderDevice *device, const char *name, bool constant_sets, bool host_cached) {
  device_ = device;
  name_ = name;
  constant_sets_ = constant_sets;
  host_cached_ = host_cached;
  ++s_resets_;  // banjo-nx (2026-10-23, batch 6): its chunks go
  chunks_.clear();
  current_ = 0;
  offset_ = kChunkGuard;  // fable2-nx (2026-11-19)
  return AddChunk(kChunkSize);
}

[[gnu::cold]] bool UploadRing::AddChunk(uint64_t min_size) {
  // Guest shaders on Vulkan read their constants with vk::RawBufferLoad from
  // these allocations: CONSTANT is what gives plume's Vulkan buffer a device
  // address (see AddressableBufferFlags).
  const auto flags = plume::RenderBufferFlag::CONSTANT | plume::RenderBufferFlag::VERTEX |
                     plume::RenderBufferFlag::INDEX | plume::RenderBufferFlag::DEVICE_ADDRESSABLE |
                     (host_cached_ ? plume::RenderBufferFlag::HOST_CACHED : plume::RenderBufferFlag::NONE);
  auto try_create = [&](uint64_t bytes) {
    return device_->createBuffer(CpuFilled(plume::RenderBufferDesc::UploadBuffer(bytes, flags)));  // port 1269
  };
  uint64_t size = std::max(kChunkSize, min_size);
  // Port 506's test (dmc_upload_ring_fail_inject): this chunk's full-size tries refused, as a driver short of memory
  // would, so the reclaim and the smaller sizes run.
  const bool inject = fail_inject_ && ++chunks_tried_ % fail_inject_ == 0;
  const uint64_t full = size;
  auto try_sized = [&](uint64_t bytes) {
    return inject && bytes == full ? std::unique_ptr<plume::RenderBuffer>() : try_create(bytes);
  };
  auto buffer = try_sized(size);
  // Port 506 (dmc_devil-nx v1.0.1, 546fed5; dmc_upload_ring_reclaim, the callback set only when on): GPU memory
  // reclaimed and the chunk tried again, then smaller chunks (8 MB, 4 MB, the request rounded up to 1 MB, the request:
  // never less than it). Without the callback: one try, as before.
  if (!buffer && reclaim_fn_) {
    reclaim_fn_();
    buffer = try_sized(size);
    if (!buffer && size > min_size) {
      uint64_t smaller[4];
      const size_t count = UploadChunkFallbacks(size, min_size, smaller);  // upload_ring_sizes.h (tested)
      for (size_t i = 0; i < count && !buffer; ++i) {
        if (auto next = try_sized(smaller[i])) {
          size = smaller[i];
          buffer = std::move(next);
        }
      }
    }
  }
  if (inject && buffer) {
    static uint32_t injected = 0;
    if (injected++ < 8)
      RGPU_INFO("Upload ring '{}': dmc_upload_ring_fail_inject: the {}-byte chunk refused, {} bytes made after the "
                "reclaim", name_, full, size);
  }
  if (!buffer) {
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_ERROR("Upload ring '{}': createBuffer({} bytes, at least {}) failed", name_, size, min_size);
    return false;
  }
  void *mapped = buffer->map();
  if (!mapped) {
    RGPU_ERROR("Upload ring '{}': map failed", name_);
    return false;
  }
  buffer->setName(std::string(name_) + " #" + std::to_string(chunks_.size()));
  Chunk chunk;
  chunk.address = buffer->getDeviceAddress();
  chunk.mapped = static_cast<uint8_t *>(mapped);
  chunk.size = size;
  if (constant_sets_) {
    // One dynamic uniform buffer each, the layout of sets 5-7 of the draw layout (render/pipeline.cpp).
    auto make_set = [&](uint32_t range) {
      plume::RenderDescriptorSetBuilder builder;
      builder.begin();
      builder.addConstantBufferDynamic(0);
      builder.end();
      std::unique_ptr<plume::RenderDescriptorSet> set = builder.create(device_);
      if (set)
        set->setBuffer(0, buffer.get(), range);
      return set;
    };
    chunk.float_constants_set = make_set(kFloatConstantsUboBytes);
    chunk.shared_constants_set = make_set(kSharedConstantsUboBytes);
    if (!chunk.float_constants_set || !chunk.shared_constants_set) {
      RGPU_ERROR("Upload ring '{}': constant descriptor sets failed", name_);
      return false;
    }
  }
  chunk.buffer = std::move(buffer);
  chunks_.push_back(std::move(chunk));
  return true;
}

void UploadRing::Reset() {
  ++s_resets_;  // banjo-nx (2026-10-23, batch 6)
  window_chunks_ = std::max(window_chunks_, current_ + 1);
  // banjo-nx: banjo_renut_memory_policy's trim interval (kTrimResets without it).
  // banjo-nx (2026-10-28, the console's new area): after kShortHeapTrimResets while the heap is short (a ring kept
  // 224-320 MB of a loading burst's chunks for over a minute, the heap's room at 18-34 MB). The window starts again
  // either way (its busiest frame's chunks stay, the rest go).
  ++window_resets_;
  if (window_resets_ >= banjo::renut_gpu::UploadTrimResets(kTrimResets, kFramesInFlight) ||
      (window_resets_ >= kShortHeapTrimResets && HeapRoomShort())) {
    // A large chunk made for one big allocation goes too; the first one stays.
    if (chunks_.size() > window_chunks_)
      chunks_.resize(std::max<size_t>(window_chunks_, 1));
    window_chunks_ = 1;
    window_resets_ = 0;
  }
  current_ = 0;
  offset_ = kChunkGuard;  // fable2-nx (2026-11-19)
  // Port 453 (2026-11-30; found by the review of the day's ports): from the guard on. Nothing is ever written below
  // kChunkGuard (every chunk's allocations start there), so once a chunk's first publish has cleaned [0, kChunkGuard)
  // (a new chunk's written / published start at 0) its lines stay clean: publishing it again each frame cleaned 64 KB
  // (1,024 lines) a chunk for nothing and counted it as published data. The GPU reads the same bytes.
  for (Chunk &chunk : chunks_)
    chunk.written = chunk.published = kChunkGuard;
}

void UploadRing::Publish() {
  if (!host_cached_)
    return;
  for (size_t i = 0; i <= current_ && i < chunks_.size(); ++i) {
    Chunk &chunk = chunks_[i];
    if (chunk.written > chunk.published) {
      // banjo-nx (2026-10-19, render-thread proposal 23): what the submit cleans, for the report (whether moving the
      // clean to another core is worth it once the constants are pushed).
      banjo::renut_gpu::CountRingPublished(chunk.written - chunk.published);
      const plume::RenderRange range(chunk.published, chunk.written);
      chunk.buffer->unmap(0, &range);  // plume: flushes the range of a persistently mapped buffer
      chunk.published = chunk.written;
    }
  }
}

void UploadRing::HandOff(std::vector<Range> &out) {
  if (!host_cached_)
    return;
  for (size_t i = 0; i <= current_ && i < chunks_.size(); ++i) {
    Chunk &chunk = chunks_[i];
    if (chunk.written > chunk.published) {
      banjo::renut_gpu::CountRingPublished(chunk.written - chunk.published);
      out.push_back({chunk.buffer.get(), chunk.published, chunk.written});
      chunk.published = chunk.written;
    }
  }
}

uint64_t UploadRing::Bytes() const {
  uint64_t bytes = 0;
  for (const Chunk &chunk : chunks_)
    bytes += chunk.size;
  return bytes;
}

UploadAllocation UploadRing::BindUsedChunk(const plume::RenderBuffer *buffer) const {
  UploadAllocation out;
  for (size_t i = 0; buffer && i <= current_ && i < chunks_.size(); ++i) {
    const Chunk &chunk = chunks_[i];
    if (chunk.buffer.get() != buffer)
      continue;
    out.ref = plume::RenderBufferReference(chunk.buffer.get(), 0);
    out.cpu = chunk.mapped;
    out.gpu_address = chunk.address;
    out.chunk_size = chunk.size;
    out.float_constants_set = chunk.float_constants_set.get();
    out.shared_constants_set = chunk.shared_constants_set.get();
    break;
  }
  return out;
}

// The next chunk, growing the ring if this frame outgrew every existing one.
[[gnu::cold, gnu::noinline]] bool UploadRing::NextChunk(uint64_t room) {
  if (current_ + 1 >= chunks_.size() && !AddChunk(room + kChunkGuard))
    return false;
  ++current_;
  SteadyOffLocked();  // port 1602: the next draw asks whether the frame is to be split (render/draw.cpp SplitWhenLongLocked)
  offset_ = kChunkGuard;  // fable2-nx (2026-11-19)
  return true;
}

// Port 1429 (host code round, 2026-12-27): the one allocation (Allocate is it with no more room than its size); it was written twice,
// and each cleared the 64 bytes of its answer before it filled them.
UploadAllocation UploadRing::AllocateWithRoom(uint64_t size, uint64_t room, uint64_t alignment) {
  if (size == 0 || chunks_.empty()) [[unlikely]]
    return {};
  room = std::max(room, size);
  alignment = std::max<uint64_t>(alignment, 16);
  do {
    Chunk &chunk = chunks_[current_];
    const uint64_t aligned = (offset_ + alignment - 1) & ~(alignment - 1);
    if (aligned + room <= chunk.size) [[likely]] {
      chunk.written = offset_ = aligned + size;
      return {.ref = plume::RenderBufferReference(chunk.buffer.get(), aligned),
              .cpu = chunk.mapped + aligned,
              .gpu_address = chunk.address ? chunk.address + aligned : 0,
              .size = static_cast<uint32_t>(size),
              .chunk_size = chunk.size,  // banjo-nx
              .float_constants_set = chunk.float_constants_set.get(),
              .shared_constants_set = chunk.shared_constants_set.get()};
    }
  } while (NextChunk(room));
  return {};
}

UploadAllocation UploadRing::Upload(const void *data, uint64_t size, uint64_t alignment) {
  UploadAllocation out = Allocate(size, alignment);
  if (out && data)
    std::memcpy(out.cpu, data, size);
  return out;
}

} // namespace renut::gpu
