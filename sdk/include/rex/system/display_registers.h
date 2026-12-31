/**
 * @file        rex/system/display_registers.h
 * @brief       Port 2070 (tf2rotf-nx, mzy1996, 2026-12-28): what the GPU's registers answer the game's own code when there
 *              is no emulated GPU to ask (Renut draws). The values are GraphicsSystem::ReadRegister's.
 *
 * No other header of the SDK needed (tools/tests/display_registers_test.cpp).
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace rex::system::display_registers {

// The window GraphicsSystem registers: 0x7FC80000 to 0x7FC8FFFF, a word each four bytes.
constexpr uint32_t kBase = 0x7FC80000;
constexpr uint32_t kMask = 0xFFFF0000;
constexpr bool Inside(uint32_t address) { return (address & kMask) == kBase; }
constexpr uint32_t RegisterOf(uint32_t address) { return (address & 0xFFFF) / 4; }

struct Mode {
  uint32_t width;
  uint32_t height;
};

// The registers with an answer of their own.
constexpr bool IsFixed(uint32_t r) {
  return r == 0x0F00 || r == 0x0F01 || r == 0x194C || r == 0x1951 || r == 0x1961;
}
constexpr bool NeedsMode(uint32_t r) { return r == 0x194C || r == 0x1961; }
constexpr uint32_t Fixed(uint32_t r, Mode mode) {
  const uint32_t width = std::min(mode.width, uint32_t(0x0FFF));
  const uint32_t height = std::min(mode.height, uint32_t(0x0FFF));
  switch (r) {
    case 0x0F00: return 0x08100748;                // RB_EDRAM_TIMING
    case 0x0F01: return 0x0000200E;                // RB_BC_CONTROL
    case 0x194C: return height;                    // D1MODE_V_COUNTER: in the vertical blank
    case 0x1951: return 1;                         // the interrupt status: a vertical blank (Direct3D's handler asks for it)
    case 0x1961: return (width << 16) | height;    // D1MODE_VIEWPORT_SIZE
    default: return 0;
  }
}

// The display's block (0x1800 to 0x1BFF) keeps what the game writes, as the emulated GPU's register file does; a write
// elsewhere (the ring's write pointer) has nobody to go to, and those registers read 0.
constexpr uint32_t kFirstKept = 0x1800;
constexpr uint32_t kKept = 0x400;

class File {
 public:
  template <class ModeOf>
  uint32_t Read(uint32_t address, ModeOf&& mode_of) const {
    const uint32_t r = RegisterOf(address);
    if (IsFixed(r)) {
      return Fixed(r, NeedsMode(r) ? mode_of() : Mode{});
    }
    const uint32_t k = r - kFirstKept;
    return k < kKept ? words_[k].load(std::memory_order_relaxed) : 0;
  }
  void Write(uint32_t address, uint32_t value) {
    const uint32_t k = RegisterOf(address) - kFirstKept;
    if (k < kKept) {
      words_[k].store(value, std::memory_order_relaxed);
    }
  }

 private:
  std::array<std::atomic<uint32_t>, kKept> words_{};
};

// The vertical blanks of a host thread (port 295's fallback): the next one's time after the one due at `due`, looked at at
// `now`. The grid stays, so the rate is the display's whatever a call takes; after a hold of more than four, a new grid.
constexpr int64_t PeriodNs(double hz) { return int64_t(1e9 / (hz >= 24.0 && hz <= 240.0 ? hz : 60.0)); }
constexpr int64_t NextDue(int64_t due, int64_t now, int64_t period) {
  return now - due > period * 4 ? now + period : due + period;
}

}  // namespace rex::system::display_registers
