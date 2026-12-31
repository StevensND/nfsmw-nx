/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2015-2020 Ben Vanik. All rights reserved.                        *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    2026 Tom Clay <tomc@tctechstuff.com>
 *              Modified for rexglue - Xbox 360 recompilation framework
 *
 * @changes     - Consolidated bit.h and byte.h into single header
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include <rex/assert.h>
#include <rex/types.h>

namespace rex::stream {

//=============================================================================
// BitStream - Bit-level stream operations
//=============================================================================

// Port 1502 (host code round, 2026-12-27): all but Write and Copy in line. The XMA decoder reads a frame's length and its
// header's fields with them, some ten calls a frame of the sound, each to a function of its own that called two more
// (Read -> Peek, Advance -> SetOffset); with the count known where it is read the masks and shifts are constants. The bits
// that come back, the end of the stream and the asserts are the same.
class BitStream {
 public:
  BitStream(uint8_t* buffer, size_t size_in_bits) : buffer_(buffer), size_bits_(size_in_bits) {}

  const uint8_t* buffer() const { return buffer_; }
  uint8_t* buffer() { return buffer_; }
  size_t offset_bits() const { return offset_bits_; }
  size_t size_bits() const { return size_bits_; }

  void Advance(size_t num_bits) { SetOffset(offset_bits_ + num_bits); }
  void SetOffset(size_t offset_bits) {
    assert_false(offset_bits > size_bits_);
    offset_bits_ = std::min(offset_bits, size_bits_);
  }
  size_t BitsRemaining() { return size_bits_ - offset_bits_; }

  // Note: num_bits MUST be in the range 0-57 (inclusive)
  uint64_t Peek(size_t num_bits) {
    // FYI: The reason we can't copy more than 57 bits is:
    // 57 = 7 * 8 + 1 - that can only span a maximum of 8 bytes.
    // We can't read in 9 bytes (easily), so we limit it.
    assert_false(num_bits > 57);
    assert_false(offset_bits_ + num_bits > size_bits_);

    size_t offset_bytes = offset_bits_ >> 3;
    size_t rel_offset_bits = offset_bits_ & 7;

    // offset -->
    // ..[junk]..| target bits |....[junk].............
    uint64_t bits = *(uint64_t*)(buffer_ + offset_bytes);

    // We need the data in little endian.
    // TODO: Have a flag specifying endianness of data?
    bits = rex::byte_swap(bits);

    // Shift right
    // .....[junk]........| target bits |
    bits >>= 64 - (rel_offset_bits + num_bits);

    // AND with mask
    // ...................| target bits |
    bits &= (1ULL << num_bits) - 1;

    return bits;
  }
  uint64_t Read(size_t num_bits) {
    uint64_t val = Peek(num_bits);
    Advance(num_bits);

    return val;
  }
  bool Write(uint64_t val, size_t num_bits);  // TODO(DrChat): Not tested!

  size_t Copy(uint8_t* dest_buffer, size_t num_bits);

 private:
  uint8_t* buffer_ = nullptr;
  size_t offset_bits_ = 0;
  size_t size_bits_ = 0;
};

//=============================================================================
// ByteStream - Byte-level stream operations
//=============================================================================

class ByteStream {
 public:
  ByteStream(uint8_t* data, size_t data_length, size_t offset = 0);
  ~ByteStream();

  void Advance(size_t num_bytes);
  void Read(std::span<uint8_t> buf);
  void Write(std::span<const uint8_t> buf);

  // Convenience overloads for void* (legacy compatibility)
  void Read(void* buf, size_t len) {
    return Read(std::span<uint8_t>(reinterpret_cast<uint8_t*>(buf), len));
  }
  void Write(const void* buf, size_t len) {
    return Write(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(buf), len));
  }

  const uint8_t* data() const { return data_; }
  uint8_t* data() { return data_; }
  size_t data_length() const { return data_length_; }

  size_t offset() const { return offset_; }
  void set_offset(size_t offset) { offset_ = offset; }

  template <typename T>
  T Read() {
    T data;
    Read(std::span<uint8_t>(reinterpret_cast<uint8_t*>(&data), sizeof(T)));
    return data;
  }

  template <typename T>
  void Write(T data) {
    Write(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&data), sizeof(T)));
  }

  void Write(const std::string_view str) {
    Write(uint32_t(str.length()));
    Write(str.data(), str.length() * sizeof(char));
  }

  void Write(const std::u16string_view str) {
    Write(uint32_t(str.length()));
    Write(str.data(), str.length() * sizeof(char16_t));
  }

 private:
  uint8_t* data_ = nullptr;
  size_t data_length_ = 0;
  size_t offset_ = 0;
};

template <>
std::string ByteStream::Read();

template <>
std::u16string ByteStream::Read();

}  // namespace rex::stream
