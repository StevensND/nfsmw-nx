// Port 1346 (FSR 3.1, 2026-12-27): see fsr3_record.h.
#include "renut_engine/gpu/render/fsr3_record.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <system_error>
#include <vector>

#if defined(__SWITCH__)
#include <unistd.h>  // ftruncate
#endif

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/fsr3_scene.h"
#include "renut_engine/gpu/render/textures.h"

REXCVAR_DEFINE_INT32(renut_fsr3_record, 0, "Renut/Debug",
                     "Port 1346, a diagnostic: with FSR 3.1, so many frames one after the other to fsr3rec/ beside the program (what "
                     "went in and what came out, raw; at most 96 MB), renut_fsr3_record_times times: with our passes and the original's "
                     "by turns, the first two of a still picture (what came out alone, twice as many), the others when the camera "
                     "moves. The game stands still while it writes. 0: off")
    .range(0, 32)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_fsr3_record_times, 6, "Renut/Debug", "Port 1346: how many recordings renut_fsr3_record makes")
    .range(1, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(renut_fsr3_record_px, 1.5, "Renut/Debug",
                      "Port 1346: a recording of a moving picture begins when the camera's motion is so many pixels a frame at the "
                      "picture's middle")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::fsr3 {
namespace {

constexpr uint32_t kImages = 3, kConstants = 256;
constexpr uint32_t kWarm = 90;          // frames with a chain before its recording: its history is full
constexpr uint32_t kOnTheWay = 8;       // frames until the GPU has surely made the last copy
constexpr uint64_t kMostBytes = 96ull << 20;

// Before each picture in the file.
struct Head {
  char magic[8] = {'F', 'S', 'R', '3', 'R', 'E', 'C', '1'};
  uint32_t bytes = 0;       // of the picture after it, its rows one after the other
  uint32_t image = 0;       // 0 what came out, 1 what went in, 2 the motion and depth our passes saw
  uint32_t frame = 0;       // the renderer's count: a gap is a frame without FSR 3.1
  uint32_t original = 0, format = 0, width = 0, height = 0, phases = 0, fresh = 0, constant_bytes = 0;
  float motion = 0.0f, jitter[2] = {};
  uint8_t constants[kConstants] = {};
};
struct Picture {
  Head head;
  std::unique_ptr<plume::RenderBuffer> buffer;
  uint32_t row_bytes = 0, tight_bytes = 0;
};
enum class Step { kWarm, kWait, kRun, kSettle, kWrite };
struct Recorder {
  int done = 0;  // recordings
  Step step = Step::kWarm;
  uint32_t warm = 0, frames = 0, wanted = 0, written = 0;
  uint64_t last = 0;
  bool drop = false;  // not to be written: its buffers wait for the GPU all the same
  std::vector<Picture> pictures;
  std::FILE *file = nullptr;
  std::vector<uint8_t> bytes;  // one picture with its head, in cached memory
  uint64_t size = 0;
  std::chrono::steady_clock::time_point begun;
} g_rec;

uint32_t TexelBytes(plume::RenderFormat f) { return f == plume::RenderFormat::R16G16B16A16_FLOAT ? 8 : 4; }

void EndLocked(const char *what) {
  if (g_rec.file)
    std::fclose(g_rec.file);
  RGPU_INFO("[renut] FSR 3.1 recording {}: {}", g_rec.done, what);
  const int done = g_rec.done + 1;
  g_rec = Recorder{};
  g_rec.done = done;
}

// A still picture is looked at for what shakes in it: the output alone, for more than one round of the jitter.
bool Still() { return g_rec.done < 2; }

// The buffers of a recording, before it begins (they take a while to make).
bool RoomLocked(std::initializer_list<RecordImage> images) {
  uint64_t frame = 0;
  for (const RecordImage &i : images)
    if (i.texture && (!frame || !Still()))
      frame += uint64_t((i.width + 63) / 64 * 64) * i.height * TexelBytes(i.format);
  g_rec.wanted = uint32_t(std::min<uint64_t>(uint64_t(REXCVAR_GET(renut_fsr3_record)) * (Still() ? 2 : 1), kMostBytes / std::max<uint64_t>(frame, 1)));
  for (uint32_t n = 0; n < g_rec.wanted; ++n) {
    uint32_t at = 0;
    for (const RecordImage &i : images) {
      if (i.texture && (!at || !Still())) {
        Picture p;
        p.tight_bytes = i.width * TexelBytes(i.format);
        p.row_bytes = (i.width + 63) / 64 * 64 * TexelBytes(i.format);
        p.head.image = at;
        p.head.format = uint32_t(i.format);
        p.head.width = i.width;
        p.head.height = i.height;
        p.head.bytes = p.tight_bytes * i.height;
        p.buffer = State().device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(p.row_bytes) * i.height));
        if (!p.buffer)
          return false;
        g_rec.pictures.push_back(std::move(p));
      }
      ++at;
    }
  }
  return !g_rec.pictures.empty();
}

// The card is slow with small writes and with a file that grows (0.3 MB/s the first time, 2026-12-27: a row a write, 200 s): the
// file has its whole size from the start, and a picture goes out in one write, from cached memory.
bool OpenLocked() {
  Recorder &r = g_rec;
  const std::filesystem::path folder = rex::filesystem::GetExecutableFolder() / "fsr3rec";
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  const std::string path = (folder / fmt::format("r{:02d}.bin", r.done)).generic_string();
  r.file = std::fopen(path.c_str(), "wb");
  if (!r.file)
    return false;
  std::setvbuf(r.file, nullptr, _IONBF, 0);
  size_t most = 0;
  for (const Picture &p : r.pictures) {
    const size_t each = sizeof(Head) + p.head.bytes;
    r.size += each;
    most = std::max(most, each);
  }
#if defined(__SWITCH__)
  if (ftruncate(fileno(r.file), off_t(r.size)) != 0)
    RGPU_WARN("[renut] FSR 3.1 recording {}: the card gives no {} MB at once, it is written as it grows", r.done, r.size >> 20);
#endif
  r.bytes.resize(most);
  r.begun = std::chrono::steady_clock::now();
  RGPU_INFO("[renut] FSR 3.1 recording {}: {} frames ({}), {} MB, to {}", r.done, r.frames, r.done & 1 ? "the original" : "ours",
            r.size >> 20, path);
  return true;
}

void WriteOne() {
  Recorder &r = g_rec;
  if (!r.file && !OpenLocked())
    return EndLocked("its file could not be made");
  Picture &p = r.pictures[r.written++];
  const auto *data = static_cast<const uint8_t *>(p.buffer->map());
  if (!data)
    return EndLocked("a picture could not be read");
  std::memcpy(r.bytes.data(), &p.head, sizeof(p.head));
  uint8_t *to = r.bytes.data() + sizeof(p.head);
  for (uint32_t y = 0; y < p.head.height; ++y, to += p.tight_bytes)
    std::memcpy(to, data + size_t(y) * p.row_bytes, p.tight_bytes);
  p.buffer->unmap();
  p.buffer.reset();
  if (std::fwrite(r.bytes.data(), sizeof(p.head) + p.head.bytes, 1, r.file) != 1)
    return EndLocked("the card took no more");
  if (r.written == r.pictures.size()) {
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - r.begun).count();
    EndLocked(fmt::format("written in {:.1f} s ({:.1f} MB/s)", seconds, double(r.size) / 1048576.0 / std::max(seconds, 1e-3)).c_str());
  }
}

}  // namespace

int RecordChainLocked() {
  static const int32_t frames = REXCVAR_GET(renut_fsr3_record), times = REXCVAR_GET(renut_fsr3_record_times);
  return frames <= 0 || g_rec.done >= times ? -1 : g_rec.done & 1;
}

bool AbOffLocked(int target) { return banjo::renut_gpu::g_ab_off_plain == target && RecordChainLocked() < 0; }

void RecordFrameLocked(std::initializer_list<RecordImage> images, const void *constants, size_t bytes, const Scene &scene, bool original) {
  Recorder &r = g_rec;
  const uint64_t frame = TextureFrameLocked();
  switch (r.step) {
    case Step::kWarm:
      if (++r.warm < kWarm)
        return;
      if (!RoomLocked(images))
        return EndLocked("no memory for it");
      r.step = Step::kWait;
      RGPU_INFO("[renut] FSR 3.1 recording {}: ready, {} frames ({}){}", r.done, r.wanted, r.done & 1 ? "the original" : "ours",
                Still() ? " of a still picture" : ", once the camera moves");
      return;
    case Step::kWait:
      if (Still() ? scene.motion > 0.05f : scene.motion < float(REXCVAR_GET(renut_fsr3_record_px)))
        return;
      r.step = Step::kRun;
      [[fallthrough]];
    case Step::kRun: {
      plume::RenderCommandList *cmd = State().command_list;
      const size_t each = r.pictures.size() / r.wanted;
      size_t at = size_t(r.frames) * each;
      for (const RecordImage &i : images) {
        if (!i.texture || (Still() && &i != images.begin()))
          continue;
        Picture &p = r.pictures[at++];
        if (p.head.width != i.width || p.head.height != i.height || p.head.format != uint32_t(i.format)) {
          r.drop = true;  // (the copies made so far may still be on their way into the buffers)
          r.last = frame;
          r.step = Step::kSettle;
          return;
        }
        p.head.frame = uint32_t(frame);
        p.head.original = original;
        p.head.phases = scene.phases;
        p.head.fresh = scene.fresh;
        p.head.motion = scene.motion;
        std::copy_n(scene.jitter, 2, p.head.jitter);
        p.head.constant_bytes = uint32_t(std::min<size_t>(bytes, kConstants));
        std::memcpy(p.head.constants, constants, p.head.constant_bytes);
        const plume::RenderTextureLayout before = *i.layout;
        cmd->barriers(plume::RenderBarrierStage::COPY, plume::RenderTextureBarrier(i.texture, plume::RenderTextureLayout::COPY_SOURCE));
        cmd->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(p.buffer.get(), i.format, i.width, i.height, 1,
                                                                                p.row_bytes / TexelBytes(i.format)),
                               plume::RenderTextureCopyLocation::Subresource(i.texture));
        cmd->barriers(plume::RenderBarrierStage::GRAPHICS, plume::RenderTextureBarrier(i.texture, before));
      }
      r.last = frame;
      if (++r.frames == r.wanted)
        r.step = Step::kSettle;
      return;
    }
    case Step::kSettle:
      if (frame - r.last < kOnTheWay)
        return;
      if (r.drop)
        return EndLocked("the picture's size changed: nothing written");
      r.step = Step::kWrite;
      [[fallthrough]];
    case Step::kWrite:
      return WriteOne();
  }
}

}  // namespace renut::gpu::fsr3
