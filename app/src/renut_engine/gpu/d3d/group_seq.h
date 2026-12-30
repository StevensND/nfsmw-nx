/**
 * @file    gpu/d3d/group_seq.h
 * @brief   The mesh draws of a frame in their order, with the guest lines each reads, and the last frame's list as the guess of what comes next.
 *          Hints only. No dependencies: tools/tests/group_seq_test.cpp checks it on the PC.
 *
 * tabletennis-nx (2026-12-29): a draw of a mesh goes group -> its two buffers' structs -> their Direct3D headers -> the kept shadows, each a
 * line that is only known once the one before is here. The last frame made the same draw with the same addresses, so they can be asked for
 * together, a draw ahead.
 */
#pragma once

#include <cstdint>

namespace renut::gpu::native {

struct GroupDraw {
  uint32_t key = 0;  // the group's address and which of its vertices, not 0
  uint32_t index_struct = 0, vertex_struct = 0, index_header = 0, vertex_header = 0;
  uint32_t kept = 0;          // the sets of the two headers' kept shadows, 16 bits each
  uint32_t second = 0, second_header = 0;  // the second vertex buffer's, or 0
};
static_assert(sizeof(GroupDraw) == 32);

struct GroupSeq {
  static constexpr uint32_t kMax = 2048;  // a frame's draws (672 in a match, a part of them meshes); more are not kept
  static constexpr uint32_t kFar = 16;    // how far a draw is looked for when another one is due
  alignas(64) GroupDraw list[2][kMax + kFar + 1] = {};  // (zeros after a list's end: no draw has the key 0)
  uint32_t now = 0, count = 0;  // the list being written, and how many it has
  uint32_t due = 0;             // the place in the other one

  // The last frame's entry of this draw, whose successor is the entry behind it; null: it had none near here (the place stays).
  [[gnu::always_inline]] const GroupDraw *Find(uint32_t key) {
    const GroupDraw *const at = &list[now ^ 1][due];
    if (at->key == key) [[likely]] {
      ++due;
      return at;
    }
    return Look(key);
  }
  // Where this draw is written down (a place behind the end, over and over, when the list is full).
  [[gnu::always_inline]] GroupDraw &Add() {
    const uint32_t n = count;
    count = n < kMax ? n + 1 : n;
    return n < kMax ? list[now][n] : spare;
  }
  // The end of a frame.
  void Frame() {
    list[now][count].key = 0;  // its end (what is behind it is never looked at)
    now ^= 1;
    count = due = 0;
  }

 private:
  GroupDraw spare = {};
  [[gnu::noinline]] const GroupDraw *Look(uint32_t key) {
    const GroupDraw *const from = &list[now ^ 1][due];
    for (uint32_t i = 1; i < kFar && from[i - 1].key; ++i)
      if (from[i].key == key) {
        due += i + 1;
        return from + i;
      }
    return nullptr;
  }
};

}  // namespace renut::gpu::native
