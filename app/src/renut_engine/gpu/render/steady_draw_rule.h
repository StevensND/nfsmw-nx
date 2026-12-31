// Port 1600 (host code speed round, 2026-12-27): which changes of the device leave a draw what the draw before it was but for its
// geometry and its constants (render/draw.cpp SteadyDrawLocked). A pure rule: tools/tests/steady_draw_test.py.
//
// The fields are render/draw.h's DrawField bits: what the recording side says changed in the device since the draw before.
// FastDrawLocked keeps an answer (targets, textures, viewport, bools, render state, pipeline) while the fields it reads stand;
// a draw whose fields stand but for those below keeps every one of them.
#pragma once

#include <cstdint>

namespace renut::gpu::steady {

enum class Fields : uint8_t {
  kOther,   // something the draw's state is made from changed: FastDrawLocked's
  kSame,    // nothing it is made from
  kByWords  // a chunk that also holds the targets' or the textures' words changed: they are compared
};

// 'geometry': the fields the geometry's own steps read at every draw (streams, indices, the vertex fetch constants).
// 'unread': the fields no kept answer reads. 'words': the targets' and the textures' (their chunks hold other words too).
constexpr Fields FieldsOf(uint32_t fields, uint32_t geometry, uint32_t unread, uint32_t words) {
  if (fields & ~(geometry | unread | words))
    return Fields::kOther;
  return (fields & words) ? Fields::kByWords : Fields::kSame;
}

// Whether the draw of chain number 'now' comes right after the kept one ('kept': 0, none).
constexpr bool Follows(uint64_t kept, uint64_t now) { return kept != 0 && kept + 1 == now; }

// Whether any of the chunks of 'sampled' changed: the chunk masks of the sampled texture slots, together (port 1604; the slots' masks
// were put together again at every draw).
constexpr bool ChunksChanged(const uint64_t sampled[2], const uint64_t changed[2]) {
  return ((changed[0] & sampled[0]) | (changed[1] & sampled[1])) != 0;
}

}  // namespace renut::gpu::steady
