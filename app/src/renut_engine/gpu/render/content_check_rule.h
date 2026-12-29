/**
 * @file    gpu/render/content_check_rule.h
 * @brief   Port 1430 (host code round, 2026-12-27): which of its two fetch constants a texture's content check of the
 *          frame takes, and how many bytes its hash reads. Checked by tools/tests/content_check_rule_test.cpp;
 *          render/textures.cpp RefreshBindingLocked and KnowGuestExtent use them.
 *
 * The rule is BindTextureLocked's: the header's fetch, unless the header is no texture or lies on another page than the
 * device's fetch says (then the device's); where the device's fetch is a texture too, the device's when the two do not
 * describe the same data (format, endianness, address, size, dimension), and, with banjo_renut_device_swizzle, when they
 * differ in what else a texture is made from in dwords 0, 3 and 5 (signs, pitch, tiling, swizzle, exponent, mips' address).
 * It was worked out through two masked copies and two loops; here from the difference of the words, two at a time: one test
 * answers "the header's", which is nearly every check.
 */
#pragma once

#include <cstdint>
#include <cstring>

namespace renut::gpu {

enum class CheckFetch : uint8_t {
  kHeader,
  kDevice,
  kDeviceWithSwizzleKey,  // the device's with banjo_renut_device_swizzle, else the header's
  kNone,                  // neither is a texture
};

// A fetch constant's six dwords two at a time (the even dword low), in the host's byte order: they stay in registers.
struct FetchPairs {
  uint64_t w01, w23, w45;
  static FetchPairs Of(const uint32_t dword[6]) {
    FetchPairs p;
    std::memcpy(&p.w01, dword, 8);
    std::memcpy(&p.w23, dword + 2, 8);
    std::memcpy(&p.w45, dword + 4, 8);
    return p;
  }
  void Store(uint32_t dword[6]) const {
    std::memcpy(dword, &w01, 8);
    std::memcpy(dword + 2, &w23, 8);
    std::memcpy(dword + 4, &w45, 8);
  }
};
// The two 32-bit words of 'v', each with its bytes the other way round.
[[gnu::always_inline]] inline uint64_t SwapWordPair(uint64_t v) {
#if defined(__aarch64__)
  uint64_t r;
  __asm__("rev32 %0, %1" : "=r"(r) : "r"(v));
  return r;
#else
  v = ((v & 0x00FF00FF00FF00FFull) << 8) | ((v >> 8) & 0x00FF00FF00FF00FFull);
  return ((v & 0x0000FFFF0000FFFFull) << 16) | ((v >> 16) & 0x0000FFFF0000FFFFull);
#endif
}
// The fetch TextureFetch::FromHeader makes from a texture header's 24 bytes in guest memory; 'address' is
// TextureFetch::HeaderAddressWord.
template <typename Address>
[[gnu::always_inline]] inline FetchPairs PairsFromHeader(const void *format, Address &&address) {
  FetchPairs p;
  const auto *bytes = static_cast<const unsigned char *>(format);
  std::memcpy(&p.w01, bytes, 8);  // (one at a time: a copy of all 24 goes through the stack)
  std::memcpy(&p.w23, bytes + 8, 8);
  std::memcpy(&p.w45, bytes + 16, 8);
  p.w01 = SwapWordPair(p.w01);
  p.w23 = SwapWordPair(p.w23);
  p.w45 = SwapWordPair(p.w45);
  p.w01 = uint32_t(p.w01) | (uint64_t(address(uint32_t(p.w01 >> 32))) << 32);
  p.w45 = uint32_t(p.w45) | (uint64_t(address(uint32_t(p.w45 >> 32))) << 32);
  return p;
}

[[gnu::always_inline]] inline CheckFetch PickCheckFetch(const FetchPairs &h, const FetchPairs &d) {
  const uint64_t x01 = h.w01 ^ d.w01, x23 = h.w23 ^ d.w23, x45 = h.w45 ^ d.w45;
  // The bits that matter (render/textures.cpp kDescMask; dword 4, the mip range, never decides).
  const uint64_t differ = (x01 & 0xFFFFFFFFFFC003FFull) | (x23 & 0x0007FFFFFFFFFFFFull) | (x45 & 0xFFFFFE0000000000ull);
  const bool header_texture = (h.w01 & 3u) == 2u;
  if (differ == 0 && header_texture) [[likely]]
    return CheckFetch::kHeader;
  const bool device_texture = (d.w01 & 3u) == 2u;
  if (!header_texture || (x01 >> 44) != 0)  // no texture, or another base page
    return device_texture ? CheckFetch::kDevice : CheckFetch::kNone;
  if (!device_texture)
    return CheckFetch::kHeader;
  if ((x01 >> 32) != 0 || uint32_t(x23) != 0 || (x45 & (uint64_t(0x600u) << 32)) != 0)  // dwords 1, 2, 5's dimension
    return CheckFetch::kDevice;
  return differ ? CheckFetch::kDeviceWithSwizzleKey : CheckFetch::kHeader;
}

// The bytes SampleHash reads of a guest extent (render/textures.cpp: the ends and the probes of each range).
constexpr uint32_t kSampleEndBytes = 256;
constexpr uint32_t kSampleProbes = 8;
constexpr uint32_t kSampleProbeBytes = 64;
[[gnu::always_inline]] constexpr uint32_t SampleReadBytes(uint32_t size) {
  if (size > 2 * kSampleEndBytes + kSampleProbeBytes || !size) [[likely]]  // (a texture's extents are whole pages)
    return size ? 2 * kSampleEndBytes + kSampleProbes * kSampleProbeBytes : 0;
  const uint32_t n = size < kSampleEndBytes ? size : kSampleEndBytes;
  return 2 * n + (size > 2 * n + kSampleProbeBytes ? kSampleProbes * kSampleProbeBytes : 0);
}

}  // namespace renut::gpu
