/**
 * @file    renut_engine/gpu/render/zcull_clear_rule.h
 * @brief   Port 1256 (nfsmw-nx, 2026-12-26; reworked): which depth image still has the Zcull data its last whole clear gave it, and when
 *          a clear is worth sending only for that.
 *
 * deko3d drops the Zcull data when another depth image is bound (plume_deko3d_commands.cpp, invalidateZcullAfterCopy's notes), and
 * a whole clear of the bound one makes it valid again. A frame that clears the scene's depth in its last resolve and then draws its
 * shadow maps starts the scene without any: hidden pixels are stopped by the fine depth test alone. The game's own clear at the
 * scene's start is one of a target that holds that clear already, which banjo_renut_clear_repeat leaves out.
 * Every clear these rules ask for writes what the target holds already. Judged by what the renderer binds: what plume binds by
 * itself (a decompress) is not seen, which costs the gain, never a pixel.
 * tools/tests/zcull_clear_rule_test.cpp checks it.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

class ZcullKept {
 public:
  // A whole depth clear of the bound image was recorded.
  void Cleared(const void *surface, uint64_t generation) {
    surface_ = surface;
    generation_ = generation;
  }
  // Targets are bound. 'since_last': nothing but such binds since the last one (an internal pass or a new list otherwise, taken
  // as a loss). 'depth': null for colour alone, which leaves the data.
  void Bound(bool since_last, const void *depth, uint64_t generation) {
    if (!since_last || (depth && (depth != surface_ || generation != generation_)))
      surface_ = nullptr;
  }
  bool Stands(const void *surface, uint64_t generation) const {
    return surface && surface == surface_ && generation == generation_;
  }

 private:
  const void *surface_ = nullptr;
  uint64_t generation_ = 0;
};

// What is known of a depth target bound for a draw.
struct ZcullClearInputs {
  bool stands;          // ZcullKept::Stands
  bool tests_depth;     // the draw has the depth test on
  bool holds_clear;     // the image holds its last whole clear: its depth known, nothing written and no other image since
  bool stencil_known;   // that clear's stencil too
  bool stencil_used;    // anything has used its stencil
  bool shared;          // a resolve was left in its image, or something else follows what is written to it
  bool writable;        // in the layout a clear needs
  uint32_t width, height;
};
constexpr uint64_t kZcullClearPixels = 512 * 512;  // a clear costs its target's bandwidth: only where hidden pixels cost more

constexpr bool ZcullClearAtBind(const ZcullClearInputs &in) {
  return !in.stands && in.tests_depth && in.holds_clear && (in.stencil_known || !in.stencil_used) && !in.shared && in.writable &&
         uint64_t(in.width) * in.height >= kZcullClearPixels;
}

// Whether a depth clear of what the target holds already can still be left out.
constexpr bool ZcullLetsClearGo(bool key_on, bool clears_depth, bool stands) { return !key_on || !clears_depth || stands; }

}  // namespace renut::gpu
