// Port 1144 (cars2-nx, Bizzero's b99c5cb12, 2026-12-26): which export address registers a draw's pipeline key specialises.
// PipelineKey::sasrt_words[8] (constant 940) has a bit for each float constant r < 31 whose z word (a memexport's format) is in
// [9]-[11] (941-943). Only c0-c31 were looked at, so a shader that exports through c32 and up (Cars 2: c36-c49) packed every
// value through the switch over all formats, and had no windows from the constant buffer (944). Now the first 32 registers with
// one: which 32 is in bits 24-26 of [9], which the format never uses (its mask is 0x73F07), and constant 946 for the shader.
// 0, the key and the shader of before, for every shader whose first export register is under c32. Pure: tools/tests/
// export_words_test.cpp.
#pragma once

#include <cstdint>

namespace renut::gpu::export_words {

inline constexpr uint32_t kFormatBits = 0x00073F07u;  // memExport's: the endian 0-2, the format 8-13, the number format 16-18
inline constexpr uint32_t kBankShift = 24, kBankMask = 7u;

// The 32 registers (0 to 7) whose export registers are specialised, of an entry's memExportConstants; 0 without any, and
// when only c0-c31 may be (the key off).
constexpr uint32_t Bank(const uint32_t (&exports)[8], bool any_register) {
  if (any_register)
    for (uint32_t bank = 0; bank < 8; ++bank)
      if (exports[bank])
        return bank;
  return 0;
}

// Its registers a constant can name (bit 31 of a set has no order below it).
constexpr uint32_t Registers(const uint32_t (&exports)[8], uint32_t bank) {
  return exports[bank & 7u] & 0x7FFFFFFFu;
}

// [9] from the first register's format word and the bank, and back: constants 941 and 946.
constexpr uint32_t WithBank(uint32_t format, uint32_t bank) {
  return (format & kFormatBits) | (bank & kBankMask) << kBankShift;
}
constexpr uint32_t BankOf(uint32_t word9) { return (word9 >> kBankShift) & kBankMask; }
constexpr uint32_t FormatOf(uint32_t word9) { return word9 & ((1u << kBankShift) - 1u); }

static_assert(((kBankMask << kBankShift) & kFormatBits) == 0);

}  // namespace renut::gpu::export_words
