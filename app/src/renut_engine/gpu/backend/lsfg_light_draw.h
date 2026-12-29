#pragma once
// Port 1210 (fh1-nx, KazekiKitten, GPL-3.0-or-later, 2026-12-26; its Pintor): the generated frame of LSFG's light form
// (lsfg_light.h), one fullscreen draw into the swap image on the present thread's own queue. Everything it needs is its own
// (two shaders, a sampler, a table of descriptors a slot): no plume layout, no state of the game's queue.
#include <array>
#include <cstdint>
#include <deko3d.h>
#include <memory>
#include <string>

namespace renut::gpu::lsfg_light {

class Draw {
 public:
  static constexpr uint32_t kSlots = 6;  // the present thread's jobs in flight, each with up to three pictures (port 2006)
  // The caller's memory blocks (port 1213: plume's, which say no where deko3d's own creation ends the process).
  struct Blocks {
    DkMemBlock (*make)(DkDevice device, uint32_t size, uint32_t flags) = nullptr;
    void (*destroy)(DkMemBlock block) = nullptr;
  };
  // null (and why) when its memory or its shaders cannot be had: the caller runs the whole chain.
  static std::unique_ptr<Draw> Make(DkDevice device, const Blocks &blocks, std::string &why);
  ~Draw();
  Draw(const Draw &) = delete;
  Draw &operator=(const Draw &) = delete;

  struct Sources {
    const DkImage *before = nullptr, *now = nullptr, *motion = nullptr;
  };
  // The draw into 'target' (w x h), for the present thread's list of slot 'slot'. The images' descriptors and the
  // constants are written by the list itself (in the queue's order), so nothing here is kept from one frame to the next
  // and the images may be others each time. The caller has a Full barrier before it and one after.
  // time (port 2006): where the picture is between the frame before (0) and the new one (1): the nearer one weighs more.
  void Record(DkCmdBuf cmd, uint32_t slot, const Sources &from, const DkImage &target, uint32_t w, uint32_t h,
              const std::array<float, 4> &constants, float time = 0.5f);

 private:
  Draw() = default;
  Blocks blocks_;
  DkMemBlock code_ = nullptr, data_ = nullptr;
  DkShader vertex_{}, fragment_{};
  bool drawn_ = false;  // the first draw drops the shader caches: the code's address may have held another's
};

}  // namespace renut::gpu::lsfg_light
