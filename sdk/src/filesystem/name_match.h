// Port 1479 (host code round, 2026-12-27): two guest names compared without regard to ASCII case, byte by byte. utf8_equal_case decodes both
// sides codepoint by codepoint, for every child of a folder and every link and device a path is held against. Its decoder gives two
// different byte strings never the same codepoints (a byte that is no UTF-8 is a codepoint of its own), and it folds A-Z alone: so the
// answer is that of the bytes. tools/tests/name_match_test.cpp holds the two against each other, with broken UTF-8 too.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rex::filesystem {

// The first `size` bytes of both.
inline bool SameNameBytes(const char* a, const char* b, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    const uint8_t x = uint8_t(a[i]), y = uint8_t(b[i]);
    if (x == y) continue;
    const uint8_t letter = x | 0x20;
    if ((x ^ y) != 0x20 || letter < 'a' || letter > 'z') return false;
  }
  return true;
}

// utf8_equal_case.
inline bool SameName(std::string_view a, std::string_view b) {
  return a.size() == b.size() && SameNameBytes(a.data(), b.data(), a.size());
}

// utf8_starts_with_case, for a `name` that ends with an ASCII letter or sign (no codepoint of `path` can then reach over its end).
inline bool StartsWithName(std::string_view path, std::string_view name) {
  return path.size() >= name.size() && SameNameBytes(path.data(), name.data(), name.size());
}

}  // namespace rex::filesystem
