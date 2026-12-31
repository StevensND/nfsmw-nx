#pragma once

#include <cstddef>
#include <cstdint>

#include <rex/memory/utils.h>
#include <rex/system/xtypes.h>

namespace rex::kernel::xam {

// Port 1479 (host code round, 2026-12-27): the answer of seven exports of xam_locale.cpp, which each had the whole of it: `str` (null: no such id) into
// the game's buffer, big-endian and with its end; or two of them with a '-' between.
[[gnu::noinline]] inline uint32_t PutString(uint32_t buffer_length, char16_t* buffer, const char16_t* str) {
  if (buffer_length >= 0x80000000u) {
    return X_E_INVALIDARG;
  }
  if (!str) {
    return X_E_NOTFOUND;
  }
  size_t size = 0;
  while (str[size]) ++size;
  if (size + 1 > buffer_length) {
    return X_HRESULT_FROM_WIN32(X_ERROR_INSUFFICIENT_BUFFER);
  }
  for (size_t i = 0; i <= size; ++i) rex::memory::store_and_swap<uint16_t>(buffer + i, uint16_t(str[i]));
  return X_E_SUCCESS;
}

[[gnu::noinline]] inline uint32_t PutPair(uint32_t buffer_length, char16_t* buffer, const char16_t* first, const char16_t* second) {
  char16_t both[8];  // (every string of xam_locale.cpp's tables has two letters)
  if (!first || !second) return PutString(buffer_length, buffer, nullptr);
  size_t n = 0;
  while (*first && n < 3) both[n++] = *first++;
  both[n++] = u'-';
  while (*second && n < 7) both[n++] = *second++;
  both[n] = 0;
  return PutString(buffer_length, buffer, both);
}

}  // namespace rex::kernel::xam
