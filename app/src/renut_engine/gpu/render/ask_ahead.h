// Port 1831 (the Direct3D calls without a render thread, 2026-12-27; renut_direct_ask_ahead, A/B 1260): what the next draw looks up,
// asked for by the setters.
//
// With a render thread a draw waits in the ring for a moment, and the thread asks for its lines while it does the draw before
// (PrefetchItem). In the direct mode (renut_direct) a draw is made inside the game's own call: nobody looks ahead any more, and each table
// it goes through is waited for in turn. But the game says early what the draw will be made of: between the setter that names a
// shader, a declaration, a texture or an index buffer and the draw call lie the other setters and the game's own work. So the setter that
// brings something new asks for the lines the draw reads first of it. Hints only: nothing is read through them, a wrong one costs a line.
//
// Into the second cache (the last argument 2, as the ring's look-ahead, A/B 430): the draw is some hundred nanoseconds away, and the A57 has
// six fill buffers for its first.
//
// Draws collected in the mode's own ring and run some at a time: the setters' asks stand as they are (they go out while the game sets the
// draw up), and AskMeshObject (render/draw.h) belongs where the draw is QUEUED: it reads the game's live device, which is the draw's then.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "renut_engine/gpu/guest/resources.h"
#include "renut_engine/gpu/render/draw_hash.h"
#include "renut_engine/gpu/render/pass_state.h"  // port 1887

namespace renut::gpu {
// The kept surfaces' memo (render/surfaces.cpp, SurfaceMemo): 256 entries of a line each. Its place in memory, and an entry's in it (the hash
// shifted by g_pass_state.surface_memo_shift): one function for the look-up and the setter that asks.
struct SurfaceMemoLines;
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]
#endif
extern SurfaceMemoLines g_surface_memo_lines;
[[gnu::always_inline]] inline uint32_t SurfaceMemoHash(uint32_t surface_va) { return surface_va * 0x9E3779B1u; }
}  // namespace renut::gpu

namespace renut::gpu::ask_ahead {

// The texture memo (render/draw.cpp, g_texture_slot_memo): sets of four entries of two lines. The key's place, one function for the
// draw that looks and the setter that asks: the texture's header address and the first two words of its fetch constant.
inline constexpr uint32_t kMemoSetBits = 12;
inline constexpr uint32_t kMemoSetBytes = 4 * 128;
[[gnu::always_inline]] inline uint32_t TextureMemoHash(uint32_t texture_va, uint32_t fetch0, uint32_t fetch1) {
  return draw_hash::Step(draw_hash::Step(draw_hash::kSeed, uint64_t(texture_va) << 32 | fetch1), fetch0);
}

// Port 1804 (2026-12-27; renut_direct_ask_next, A/B 1221 and 1222): the lines behind those. A texture's record (HostTexture) is named by its entry
// in the memo, which is only on its way when the setter has asked for it: following it there would wait for it. So the setter
// follows the entry asked for two textures ago. Its draw is made later still: the draws are held and run some at a time (port 1823: 12 to 22 a
// row in Katamari), and the first of a frame to use a texture reads its record from the memory (FillTextures, console S16F). And a mesh object
// found asks for the one that came behind it the last time (AskNextMesh, render/draw.cpp): a held draw asks for no object of its own.
inline constexpr size_t kMemoRecordAt = 88;  // TextureSlotMemo::fx.transition[0]
inline constexpr uint32_t kRecordLine = 576;  // HostTexture's line of the frame's check (both tested in render/draw.cpp)

// The drawing thread's alone, but for the report's reads.
struct alignas(64) Asks {
  const char *memo_sets = nullptr;  // the texture memo's first set (render/draw.cpp)
  uint32_t shaders = 0, declarations = 0, textures = 0, indices = 0, meshes = 0;  // since the report's last line
  uint32_t record_line = 0;  // port 1804: kRecordLine, or 0: no record is asked for
  uint32_t last_mesh = 0;    // the mesh object found last, as its distance in bytes from the first
  uint32_t records = 0, next_meshes = 0, next_right = 0;  // the report's: records asked for; mesh objects asked for by the one before, and right
  const char *behind[2] = {};  // the sets asked for last, the older one first
};
static_assert(sizeof(Asks) == 64);
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
extern Asks g_asks;

[[gnu::always_inline]] inline void Line(const void *at) { __builtin_prefetch(at, 0, 2); }

// A shader's record: the two lines a draw reads (ports 1585 and 1741).
[[gnu::always_inline]] inline void Shader(uint32_t shader_va) {
  const ShaderLookSpan &look = g_shader_look;
  if (!ShaderLookInside(shader_va, look.base, look.granules)) [[unlikely]]
    return;
  const auto *const record = reinterpret_cast<const char *>(look.bias + shader_va);
  Line(record);
  Line(record + 64);
  ++g_asks.shaders;
}
// A vertex declaration's: its hash, mark and stream order, and the layout's first two lines (the streams in use, the first of them).
[[gnu::always_inline]] inline void Declaration(uint32_t declaration_va) {
  const ShaderLookSpan &look = g_shader_look;
  if (!ShaderLookInside(declaration_va, look.base, look.granules)) [[unlikely]]
    return;
  const auto *const first = reinterpret_cast<const char *>(look.bias + declaration_va) + kDeclarationDrawLines;
  Line(first);
  Line(first + 64);
  Line(first + 128);
  ++g_asks.declarations;
}
// Port 1804: the record of the texture asked for two textures ago, by its entry. (The entry may be another's by now, or its record gone: an
// address is all that is taken of it, and asked for.)
[[gnu::always_inline]] inline void Record(const char *set) {
  Asks &a = g_asks;
  const char *const before = a.behind[0];
  a.behind[0] = a.behind[1];
  a.behind[1] = set;
  if (!before) [[unlikely]]
    return;
  const char *record;
  std::memcpy(&record, before + kMemoRecordAt, sizeof(record));
  if (record) {
    Line(record + a.record_line);
    ++a.records;
  }
}
// A texture's entry in the memo, the set's first: the draw leaves it there (TextureMemoToFront).
[[gnu::always_inline]] inline void Texture(uint32_t texture_va, uint32_t fetch0, uint32_t fetch1) {
  const char *const sets = g_asks.memo_sets;
  if (!sets) [[unlikely]]
    return;
  const char *const set = sets + size_t(draw_hash::Slot(TextureMemoHash(texture_va, fetch0, fetch1), kMemoSetBits)) * kMemoSetBytes;
  Line(set);
  Line(set + 64);
  ++g_asks.textures;
  if (g_asks.record_line)
    Record(set);
}
// Port 1887 (2026-12-28; renut_direct): a render target's or a depth surface's entry in the kept surfaces' memo. A frame binds each for
// a pass or two, and the entry is out of the caches when the pass' first clear or draw looks it up (GetHostSurfaceLocked, console
// S24D: 12 of its 27 samples in the hub stood at the entry's first word).
[[gnu::always_inline]] inline void Target(uint32_t surface_va) {
  Line(reinterpret_cast<const char *>(&g_surface_memo_lines) + size_t(SurfaceMemoHash(surface_va) >> g_pass_state.surface_memo_shift) * 64);
}
// The guest's index buffer header, both its ends (as port 1589, which asks once the draw has begun).
[[gnu::always_inline]] inline void IndexHeader(const void *header) {
  Line(header);
  Line(static_cast<const char *>(header) + sizeof(d3d::IndexBuffer) - 1);
  ++g_asks.indices;
}

}  // namespace renut::gpu::ask_ahead
