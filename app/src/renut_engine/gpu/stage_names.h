// Port 1655 (host code round 2, 2026-12-27; in-run A/B 1154): how the command stage asks ahead for its stream's lines and for the objects that the
// commands name. (banjo_renut_record.cpp Play; tools/tests/stage_names_test.py drives this header.)
//
// The stage had a second cursor eight commands ahead of the one it plays: every command's head was read and its kind looked at twice, to
// find the one in four that names a pipeline, a framebuffer or a buffer. The recorder knows which do: each says how far it is to the next (Header::way,
// EmitNamed), the chunk's first head how far to the first. So the stage goes from one to the next, and for all other commands there are two
// compares. Prefetches only: what is played, and when, does not depend on them.
#pragma once

#include <cstdint>
#include <cstring>

namespace banjo::renut_gpu::record {

struct StageAhead {
  static constexpr uint64_t kLine = 64, kNone = UINT64_MAX;
  uint64_t named = kNone;  // the next command that names an object, not looked at yet
  uint64_t asked;          // the first line of the stream not asked for yet
  const uint64_t end;      // of the part of the stream that is played: nothing past it (the render thread may be writing there)
  const uint64_t ahead;    // how far behind a command's end the commands' objects are asked for,
  const uint64_t lead;     // and how much farther the stream's lines

  StageAhead(const uint8_t *chunk, const uint8_t *stop, uint32_t ahead_bytes, uint32_t lead_bytes)
      : asked(uint64_t(uintptr_t(chunk)) & ~(kLine - 1)), end(uint64_t(uintptr_t(stop))), ahead(ahead_bytes), lead(lead_bytes) {}

  static uint64_t Head(uint64_t at) {  // op, way and size of the command there
    uint64_t head;
    std::memcpy(&head, reinterpret_cast<const void *>(uintptr_t(at)), sizeof(head));
    return head;
  }
  static uint64_t Behind(uint64_t at, uint64_t head) {  // the named command after the one at 'at'
    const uint32_t way = uint16_t(head >> 16);
    return way ? at + uint64_t(way) * 8 : kNone;
  }
  template <typename Ask>
  [[gnu::always_inline]] void Lines(uint64_t to, Ask &&ask) {
    if (to > end)
      to = end;
    for (; asked < to; asked += kLine)
      ask(asked);
  }
  // At the chunk's first head.
  template <typename Ask>
  [[gnu::always_inline]] void Start(const uint8_t *chunk, Ask &&ask) {
    const uint64_t at = uint64_t(uintptr_t(chunk));
    Lines(at + ahead + lead, ask);
    named = Behind(at, Head(at));
  }
  // The command that ends at 'next' is about to be played: ask(line of the stream), name(op, where its payload stands).
  template <typename Ask, typename Name>
  [[gnu::always_inline]] void Move(const uint8_t *next, Ask &&ask, Name &&name) {
    const uint64_t reach = uint64_t(uintptr_t(next)) + ahead;
    Lines(reach + lead, ask);
    while (named < reach) [[unlikely]] {
      const uint64_t head = Head(named);  // (its line was asked for 'lead' bytes ago)
      name(uint16_t(head), reinterpret_cast<const uint8_t *>(uintptr_t(named + 8)));
      named = Behind(named, head);
    }
  }
};

}  // namespace banjo::renut_gpu::record
