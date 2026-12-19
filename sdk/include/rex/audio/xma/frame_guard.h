// Port 810 (mua-nx 53c8f885, xma_frame_guard): whether the frame an XMA context is about to copy fits what the copy reads and
// writes. BitStream::Copy's count and source are unsigned: a frame that starts inside the packet header (read offset below
// the 32 header bits) or is shorter than the bits to the next byte wraps them and the memcpy reads far outside its
// buffers (MUA's first level crashed the PC build on one, after FFmpeg's "broken frame" errors). Pure, so a test runs it.
#pragma once

#include <cstdint>

namespace rex::audio::xma {

// relative_offset: the read offset inside its packet, in bits (header included). frame_bits: the frame's size in bits.
// header_bits: the packet header (32). frame_header_bits: the frame's own header (15). buffer_bits: the two data halves the
// copy reads (2 x 2016 bytes x 8). out_bytes: the size of the frame buffer the copy writes (its first byte is kept).
constexpr bool FrameFitsCopy(uint64_t relative_offset, uint64_t frame_bits, uint64_t header_bits, uint64_t frame_header_bits,
                             uint64_t buffer_bits, uint64_t out_bytes) {
  if (relative_offset < header_bits || frame_bits < frame_header_bits) return false;
  const uint64_t start_bits = relative_offset - header_bits;
  const uint64_t frame_bytes = ((start_bits & 7) + frame_bits + 7) / 8;
  return start_bits + frame_bits <= buffer_bits && 1 + frame_bytes <= out_bytes;
}

}  // namespace rex::audio::xma
