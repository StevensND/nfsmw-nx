// Ports 1118 and 1120 (2026-12-26): what frame generation (lsfg_present.cpp) tells the FPS counter and the game menu, and the one thing
// the menu asks of it. Inline and without deko3d, so the game's own sources read it in every build: where LSFG is not
// built (the PC, a port without it) nothing ever writes it, and the counter and the menu are as they were.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

namespace renut::gpu::lsfg_status {

// Port 1118 (evil_within-nx 1.1.0; dmc_devil-nx, spacemarine-nx the same): the images the present thread showed in the last half second,
// a second: all of them, and the real ones (port 2006: with those left out). 0 while no frame is generated.
inline std::atomic<float> g_shown_fps{0.0f}, g_real_fps{0.0f};

// The counts of a stretch of at least kWindowNs, made into the two rates at its end.
class RateWindow {
 public:
  static constexpr uint64_t kWindowNs = 500'000'000ull;
  // An image shown at 'now'. True when a window ended: shown() and real() are its rates (0 when it had no generated image).
  bool Add(uint64_t now, bool generated) {
    if (!start_ || now < start_) {  // the first image only starts the window: rates are of the time between images
      start_ = now;
      generated_ = reals_ = left_out_ = 0;
      return false;
    }
    ++(generated ? generated_ : reals_);
    if (now - start_ < kWindowNs)
      return false;
    const double seconds = double(now - start_) / 1e9;
    shown_ = generated_ ? float(double(generated_ + reals_) / seconds) : 0.0f;
    real_ = generated_ ? float(double(reals_ + left_out_) / seconds) : 0.0f;
    start_ = now;
    generated_ = reals_ = left_out_ = 0;
    return true;
  }
  // Port 2006 (renut_lsfg_mode 4): a real frame of the game's whose refresh shows a generated one nearer in time: not shown, but the game's rate all the same.
  void LeftOut() { ++left_out_; }
  void Reset() { *this = RateWindow{}; }
  float shown() const { return shown_; }
  float real() const { return real_; }

 private:
  uint64_t start_ = 0;
  uint32_t generated_ = 0, reals_ = 0, left_out_ = 0;
  float shown_ = 0.0f, real_ = 0.0f;
};

// Port 1120: the shader cache being made on the console (lsfg_console_cache.cpp), for the menu's footer. Kept in memory by
// whoever changes it: the menu draws it every frame and never asks the SD card.
enum class CachePhase : uint8_t {
  kUnknown,   // nothing asked yet
  kLooking,   // the thread runs: is there a cache, is there a DLL
  kMaking,    // done of total shaders compiled
  kReady,     // the cache reads
  kNoDll,     // no cache and no Lossless.dll
  kFailed,    // detail says why
};
struct CacheStatus {
  CachePhase phase = CachePhase::kUnknown;
  uint32_t done = 0, total = 0;
  std::string detail;
};
inline std::mutex g_status_mutex;
inline CacheStatus g_cache_status;  // under g_status_mutex, as the next
inline std::string g_generator_error;  // why the last generator could not be made; empty: it could, or none was tried
inline void SetCache(CachePhase phase, uint32_t done = 0, uint32_t total = 0, std::string detail = {}) {
  std::lock_guard lock(g_status_mutex);
  g_cache_status = {phase, done, total, std::move(detail)};
}
inline CacheStatus Cache() {
  std::lock_guard lock(g_status_mutex);
  return g_cache_status;
}
inline void SetGeneratorError(std::string error) {
  std::lock_guard lock(g_status_mutex);
  g_generator_error = std::move(error);
}
inline std::string GeneratorError() {
  std::lock_guard lock(g_status_mutex);
  return g_generator_error;
}
// What the menu calls when it opens with LSFG on (asked false) and when one of LSFG's rows changes (asked true: also
// after a failure): makes the cache if there is none. Null where LSFG or its preparation is not built.
inline std::atomic<void (*)(bool asked)> g_prepare{nullptr};

}  // namespace renut::gpu::lsfg_status
