/**
 * @file    gpu/guest/resources.h
 * @brief   Host records behind the guest D3D objects the renderer creates.
 *          Each starts with the X360 struct the game reads (see d3d.h).
 */
#pragma once

#include <algorithm>  // port 1642: std::max
#include <cstddef>  // port 415: offsetof
#include <cstdint>
#include <vector>  // port 196
#include <memory>
#include <mutex>

#include <plume_render_interface.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/state_census.h"  // port 1640
#include "renut_engine/gpu/guest/guest_records.h"
#include "renut_engine/gpu/guest/shader_look_rule.h"  // port 1640
#include "renut_engine/gpu/render/fetch_filters.h"  // port 145
#include "renut_engine/gpu/render/vertex_format.h"
#include "shader_cache.h"

namespace renut::gpu {

struct PositionProgram;  // port 1175: render/draw_cover_rule.h
struct PixelProgram;  // port 1538: render/unseen_rule.h
struct StraightShader;  // port 1547: render/alpha_rule.h

// Common bit the XDK sets on every resource it creates itself.
constexpr u32 kCommonD3DCreated = 0x100000;

struct VertexDeclarationRecord {
  d3d::Shader x360;  // D3DVertexDeclaration header
#if defined(NFSMW_MOTOR_BASE)
  u8 nfsmw_header_pad[24 - sizeof(d3d::Shader)] = {};  // (XDK 2.0.2135's header has 12 bytes; the fields' cache lines stay as below)
#endif

  // Port 415 (2026-11-30; Fable 2 NX's of 2026-11-07, github.com/Ad0ky/Fable-2-Recomp Fable2NX c9217e51): the rest of
  // the original D3DVertexDeclaration as the guest sees it. Code that reads a declaration (Fable 2's declaration
  // builder, the XDK's own GetDeclaration) takes its element count at +24 and its elements at +52 (12 bytes each, no
  // D3DDECL_END); these offsets held Renut's host fields, so Fable 2 read a count of 0x02000000 and wrote far past its
  // table. Written once, by D3DDevice_CreateVertexDeclaration_hook (renut_declaration_guest_fields).
  be_u32 guest_count = 0;                 // +24: elements, without D3DDECL_END
  be_u32 guest_max_stream = 0;            // +28: the highest stream an element reads
  u8 guest_streams[16] = {};              // +32: 0xFF for each stream an element reads
  be_u32 guest_48 = 0;                    // +48: 0
  GuestVertexElement guest_elements[64];  // +52

  RecordKind kind = RecordKind::VertexDeclaration;
  u32 self_va = 0;

  // banjo-nx (2026-10-28, ARM audit): what a draw reads first, on the record's first line (the hash and the stream
  // order were past the layout's 512 bytes of streams, on its ninth and tenth lines: 1.6 % of the render thread in the
  // c4 console run at declaration changes).
  uint64_t layout_hash = 0;  // identifies the host input layout for pipeline keys
  // Port 1642 (speed round, 2026-12-27): what says that this is a live declaration record, as a shader's (ShaderRecord::look_mark), on
  // the line a draw reads first.
  uint64_t look_mark = 0;
  // banjo-nx (2026-10-23, batch 6): the streams its elements read (below kMaxVertexStreams), each once, in the order of
  // their first element (render/draw.cpp DrawNeedsExportFlush walked the elements at every draw). BuildDeclarationLayout.
  u8 stream_order[kMaxVertexStreams] = {};
  u8 stream_count = 0;
  // Port 1732 (2026-12-27): a number for all that 'elements' says, the same for the same ones (layout_hash leaves out where they lie in
  // the game's vertex and how they are read). Never 0 once built. In the padding on the first line.
  u32 elements_id = 0;
  std::vector<GuestVertexElement> elements;  // without D3DDECL_END
  HostVertexLayout layout;
  u32 own_number = 0;  // port 1183: its number among the declarations of the game's own (OwnDeclaration), else 0
};
#if !defined(NFSMW_MOTOR_BASE)  // nfsmw-nx (2026-12-09): NFSMW's game makes its own declarations (12-byte header)
static_assert(offsetof(VertexDeclarationRecord, guest_count) == 24 &&
              offsetof(VertexDeclarationRecord, guest_elements) == 52);  // port 415: the original's layout
#endif

struct ShaderRecord {
  d3d::Shader x360;  // D3DVertexShader / D3DPixelShader header
#if defined(NFSMW_MOTOR_BASE)
  u8 nfsmw_header_pad[24 - sizeof(d3d::Shader)] = {};  // (as in VertexDeclarationRecord)
#endif

  RecordKind kind = RecordKind::VertexShader;
  u32 self_va = 0;

  uint64_t hash = 0;
  const ShaderCacheEntry *entry = nullptr;  // nullptr: not in the cache (captured)
  // Port 1640 (speed round, 2026-12-27; renut_shader_record_look): what says that this is a live record (ShaderLookMark: its address
  // and kind; 0 until it is ready and from its destruction on), and beside it the id of the last D3DVertexShader_Bind of this shader
  // (LastBindingOf's answer, 0: none). On the first line with the entry, so that whoever starts from the shader's address asks this
  // line alone. Written under g_bindings_mutex (the id), read without a lock.
  uint64_t look_mark = 0;
  u32 last_binding = 0;
  u32 fetch_3d_mask = 0;  // kameo-nx (2026-11-03): the slots its microcode reads through tfetch3D (Fetch3DMask, d3d/hooks/shader.cpp)
  // banjo-nx (2026-10-23, render-thread round): what every draw reads, together in the record's first lines (the host
  // shader, the summary and the specialised bools were in its fourth to sixth lines, past the stride arrays). The
  // host shader is built on first use by a pipeline, under host_mutex (below).
  // banjo-nx (2026-10-28, per-draw night, banjo_renut_shared_host_shaders): owned by the host shader registry
  // (d3d/hooks/shader.cpp: one host an entry, shared by its live records), given back by ReleaseHostShader.
  plume::RenderShader *host = nullptr;
  // Port 1741 (host code speed round, 2026-12-27): the record's second line, from 'host' on, is all else a fast draw reads of a shader:
  // these bytes and the summary's first 48, the two masks of its cache entry among them. Such a draw read three lines of each of its two
  // records and one of each cache entry (two asked for); it reads two and none. What only some draws read is behind them.
  // Port 1585 (memory round 3, 2026-12-27): two bytes every fast draw reads, in the same padding: the first lay at the record's end
  // (its twelfth line; read by every draw with a pixel shader since port 1533), the second behind the masks (its fifth). A draw's other
  // reads are on the first four lines, the ones its prefetches ask for. The texture a pixel shader does nothing but copy (port 1181, at
  // 'texcoord0' below); whether bool_spec_mask is made.
  int8_t copies_fetch = -1;
  // Port 1609 (host code speed round, 2026-12-27): 1 when it is, and 2 beside it when it has a bit set (most shaders' has none, and the mask
  // itself is lines on).
  mutable uint8_t bool_spec_state = 0;
  // Port 1549 (renut_unread_textures), in the last of that padding: a pixel shader that mixes textures ('unseen' below): 1, its next pass
  // is asked which of them it can do without; above 1, not for so many passes more; 0, never. And how many in a row needed them all.
  uint8_t unread_ask = 0, unread_misses = 0;
  bool fetch_declaration_built = false;  // (2026-10-28, cache-miss audit 2: from the sixth line; 'fetch_declaration' below)
  // vivapinata-nx (2026-11-03, the white bird): the vertex shader's export mode is multipass (its header's program control word,
  // 7 in bits 24-26): its outputs are ignored and every primitive killed, so its draw only exports to memory.
  bool export_only = false;
  // Port 1572 (tabletennis-nx): its destroy is on its way to the render thread (D3DResource_Destroy_hook, any thread: only by
  // __atomic_exchange_n). In the padding after the two flags above.
  uint8_t destroy_queued = 0;
  // banjo-nx (2026-10-23, render-thread round): what every draw used to look up in memos keyed by the cache entry
  // (render/draw.cpp DrawSummaryOf): the float constant groups the shader reads (GroupSummary), whether it exports
  // (GatherMemExportStreams), whether an input is fetched by another index (DescribeBoundFetches). Made at the shader's
  // first draw, on the render thread; the city's few hundred shaders missed those memos' slots.
  struct DrawSummary {
    const u32 *used = nullptr;
    uint64_t groups = 0;
    // banjo-nx (2026-10-23, batch 6): its literal registers as pushed (render/draw.cpp LiteralRuns), or null.
    const void *literal_runs = nullptr;
    // Port 1741: its cache entry's textureFetchMask, vertexFetchMemoryMask and shaderFlags (0 without an entry).
    u32 texture_fetches = 0, memory_fetches = 0, shader_flags = 0;
    // Port 1212 (fh1-nx): what the pixel shader's alpha test compares (render/draw.cpp AlphaSourceKind), 0 until a draw
    // with an alpha test asks: 1 nothing usable, 2 its float constant alpha_register (register * 4 + component), 3
    // alpha_value.
    float alpha_value = 0.0f;
    uint16_t alpha_register = 0;
    uint8_t alpha_source = 0;
    // Port 1605 (host code speed round, 2026-12-27): what the fast draw asks of a shader, one byte (render/draw.cpp ShaderFastCase): 0 at
    // nearly every shader. It was eight tests over both summaries at each draw with other shaders.
    uint8_t fast_case = 0;
    bool known = false;
    bool has_literals = false;  // banjo-nx (2026-10-27): the cache entry's literalCount != 0 (known summaries)
    // banjo-nx (2026-10-27): whether its host shader may read gl_VertexID (plume Deko3DShaderReadsVertexId: a call and
    // a miss on the host shader at most vertex shader changes), -1 until a draw asks; the host is set once per record.
    int8_t reads_vertex_id = -1;
    bool bound_fetches = false;
    // (Port 1741: from here on the record's third line, which a fast draw does not read.)
    // banjo-nx (2026-10-27, constants): a copy of *used (the registers the shader reads).
    u32 used_words[8] = {};
    u32 valid[8] = {};  // the groups' registers (a whole upload's 'valid'; the first upload only)
    uint32_t bytes = 0;
    // deadpool-nx (deadpool_whole_sparse_streams): the input locations the vertex shader reads through the input layout
    // (bit per location; ~0: all, with the key off or without a cache entry).
    u32 vs_input_locations = ~0u;
    bool exports = false;       // (a draw asks fast_case)
    bool composite = false;  // banjo-nx (2026-10-23, batch 6): a pixel shader of the frame's final composite (CompositePs)
    // ssasr-nx (2026-12-01): or of a composite SMAA alone follows (SmaaOnlyCompositePs, the menus'); 'composite' is set
    // for these too (the draws the hooks follow stay off the fast paths), and only the gameplay ones scale the HUD.
    bool smaa_only = false;
    // 2026-12-18, Katamari: a banjo_renut_composite_after_ps pair's earlier shader (its draw is noted), and a
    // banjo_renut_ui_follow_ps final copy. The hooks run behind their draws, as behind 'composite''s (port 1605: fast ones too).
    bool composite_earlier = false;
    bool ui_follow = false;
    bool skin_once = false;  // banjo-nx (2026-10-27): a vertex shader of banjo_deko3d_skin_once's (IsSkinOnceVs)
  };
  mutable DrawSummary draw_summary;

  // Vertex shaders: what D3DVertexShader_Bind bound the shader to. The bind
  // bakes the declaration into the microcode, so a draw with no declaration
  // set uses it; a copy, as N&B releases the declaration right after binding.
  // Vertex shaders: the declaration the shader's own vfetches describe, for
  // draws with neither a declaration set nor a bind (bundle meshes). Built on
  // first use; nullptr when the shader fetches no vertex elements.
  // (Port 1741: from the record's second line to the strides, which the same draws read, those without a declaration set.)
  std::shared_ptr<VertexDeclarationRecord> bound_declaration;  // halo3-nx: shared with its binding (ApplyBindingLocked)
  std::unique_ptr<VertexDeclarationRecord> fetch_declaration;
  // The bound declaration's per-stream strides in bytes, used where SetStreamSource was given a zero stride (keep the
  // bound one); the fetch declaration's.
  u32 bound_strides[d3d::kMaxStreams] = {};
  u32 applied_binding = 0;  // halo3-nx (2026-11-03): the binding these are (ApplyBindingLocked)
  u32 fetch_strides[d3d::kMaxStreams] = {};
  // banjo-nx (banjo_gpu_bool_spec): the bools the shader's SPIR-V specialises (ShaderBoolSpecMask), read on the
  // render thread at the first draw. (Port 1741: from before the strides; 'bool_spec_state' says whether it has any.)
  mutable u32 bool_spec_mask[8] = {};

  std::mutex host_mutex;  // building host

  // renut-ultimate (2026-11-16, port 145; tw2de_nx's): its texture fetches' own filters (render/fetch_filters.h),
  // read from the microcode when made; used with banjo_renut_fetch_filters (off by default). At the end: the fields
  // every draw reads stay in the record's first lines.
  FetchFilterOverrides fetch_filters;

  // renut-ultimate (2026-11-20, port 196): TFU-nx's (2026-11-11). The container the game gave Create*Shader (virtual
  // then physical part), for D3D{Vertex,Pixel}Shader_GetFunction (d3d/hooks/shader.cpp). Kept only with
  // banjo_renut_shader_get_function on (a game that reads its shaders back: TFU did; N&B and Katamari never did).
  // (port 1640: from the first line)
  std::vector<uint8_t> container;

  // Port 1175 (mf2_nx): a vertex shader's position as instructions the CPU can run for a full-screen pass's vertices
  // (render/draw_cover_rule.h), read from the microcode when made; null for a pixel shader or what that file does not run.
  std::shared_ptr<const PositionProgram> position;
  // Port 1181 (mf2_nx; renut_restore_exchange): its TEXCOORD0 the same way, and the texture a pixel shader does nothing but copy (its
  // fetch constant; -1: another shader, or the key off): 'copies_fetch', on the record's second line.
  std::shared_ptr<const PositionProgram> texcoord0;
  // Port 1538 (renut_unseen_passes; port 1549, renut_unread_textures): a pixel shader that may be a depth of field's blur or its mix
  // (render/unseen_rule.h); else null.
  std::shared_ptr<const PixelProgram> unseen;
  // Port 1547 (renut_alpha_proof): its instructions, for what its draws' alpha can be (render/alpha_rule.h); null: not a straight line.
  std::shared_ptr<const StraightShader> straight;

  bool pixel() const { return kind == RecordKind::PixelShader; }
};
// Ports 1585 and 1741: what every draw reads of a record stays on the lines its prefetches ask for (AskShaderLines: the first two).
#if defined(__aarch64__)  // (the console's layout)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
static_assert(offsetof(ShaderRecord, host) == 64 && offsetof(ShaderRecord, copies_fetch) < 128 &&
              offsetof(ShaderRecord, bool_spec_state) < 128 && offsetof(ShaderRecord, unread_ask) < 128 &&
              offsetof(ShaderRecord, draw_summary) + offsetof(ShaderRecord::DrawSummary, bound_fetches) == 127);
static_assert(offsetof(VertexDeclarationRecord, look_mark) / 64 == offsetof(VertexDeclarationRecord, layout_hash) / 64);  // port 1642
static_assert(offsetof(VertexDeclarationRecord, elements_id) / 64 == offsetof(VertexDeclarationRecord, layout_hash) / 64);  // port 1732
static_assert(offsetof(ShaderRecord, last_binding) < 64 && offsetof(ShaderRecord, look_mark) < offsetof(ShaderRecord, last_binding));
#pragma GCC diagnostic pop
#endif

// Port 1640: where the records are (guest/shader_look_rule.h). Read by every thread, written when the first shader is made.
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
extern ShaderLookSpan g_shader_look;
void SyncShaderLook();  // the key and the in-run A/B's half taken over (banjo_renut_tuning.cpp AbApply)
// Port 1640: the renderer's own live shader record of 'kind' at 'shader_va', asked of the record itself; null: none, or one of the
// game's own in place, or the look is off (then the ways below say). Any thread, no lock: the answer is what the registry would say.
// Port 1642: a vertex declaration's record the same way.
template <typename Record>
[[gnu::always_inline]] inline Record *LookAtRecord(u32 va, RecordKind kind) {
  const ShaderLookSpan &look = g_shader_look;
  if (!ShaderLookInside(va, look.base, look.granules)) [[unlikely]]
    return nullptr;
  auto *const record = reinterpret_cast<Record *>(look.bias + va);
  if (*const_cast<const volatile u64 *>(&record->look_mark) != ShaderLookMark(va, u32(kind))) [[unlikely]]
    return nullptr;
  if (!record)
    __builtin_unreachable();  // (just read: a caller's test of the pointer goes)
  return record;
}
[[gnu::always_inline]] inline ShaderRecord *ShaderRecordAt(u32 shader_va, RecordKind kind) {
  return LookAtRecord<ShaderRecord>(shader_va, kind);
}
// Port 1831: the first of the lines a draw reads of a declaration's record (render/ask_ahead.h), from the record's address.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
inline constexpr size_t kDeclarationDrawLines = offsetof(VertexDeclarationRecord, layout_hash) & ~size_t(63);
#pragma GCC diagnostic pop
inline constexpr u32 kLookRecordBytes = std::max(sizeof(ShaderRecord), sizeof(VertexDeclarationRecord));  // (SyncShaderLook)
// Port 1642: FindRecord for a vertex declaration: its own mark, then the registry (any other address, or the look off).
VertexDeclarationRecord *FindDeclarationInRegistry(u32 va);  // d3d/hooks/shader.cpp
template <>
inline VertexDeclarationRecord *FindRecord<VertexDeclarationRecord>(u32 va, RecordKind kind) {
  if (kind != RecordKind::VertexDeclaration)
    return nullptr;
  if (auto *const record = LookAtRecord<VertexDeclarationRecord>(va, RecordKind::VertexDeclaration)) [[likely]]
    return record;
  return va ? FindDeclarationInRegistry(va) : nullptr;
}
// Port 1640: the first line of what may be a record at 'shader_va', asked for; false: the address is outside the records' block (or
// the look is off).
[[gnu::always_inline]] inline bool AskShaderRecord(u32 shader_va) {
  const ShaderLookSpan &look = g_shader_look;
  if (!ShaderLookInside(shader_va, look.base, look.granules)) [[unlikely]]
    return false;
  __builtin_prefetch(look.bias + shader_va);
  return true;
}
// Port 1741: the lines of a shader's record a draw reads.
[[gnu::always_inline]] inline void AskShaderLines(const void *record) {
  __builtin_prefetch(record);
  __builtin_prefetch(static_cast<const char *>(record) + 64);
}

// The shader bound as 'shader_va': a record the renderer created, or the host
// side of a guest object set up in place (XGRegisterVertexShader/PixelShader).
// nullptr if it is neither. Requires State().mutex.
// Port 1640: asked of the record itself first; an address that is no record of the renderer's (or any, the look off) by the tables.
ShaderRecord *FindShaderElsewhereLocked(u32 shader_va, RecordKind kind);
[[gnu::always_inline]] inline ShaderRecord *FindShaderLocked(u32 shader_va, RecordKind kind) {
  if (ShaderRecord *const record = ShaderRecordAt(shader_va, kind)) [[likely]] {
    state_census::Add(state_census::kShaderRecord);
    return record;
  }
  return shader_va ? FindShaderElsewhereLocked(shader_va, kind) : nullptr;
}
// banjo-nx (2026-10-23): prefetches what FindShaderLocked will read for this shader (no other effect).
void PrefetchShaderLocked(u32 shader_va, RecordKind kind);
// banjo-nx (2026-10-27): the record's first lines when the memo holds the shader already (prefetches only).
void PrefetchShaderRecordLocked(u32 shader_va, RecordKind kind);
// banjo-nx (2026-10-28, per-draw night): a shader record sits at the shader's own guest address (guest_records.h), so
// Replay's stream fetches its first three lines from an op's recorded word alone, an op ahead (no memo look: A/B 49's
// look in the memo cost more than it saved); then, at the op itself, the lines behind it a shader change reads (its
// cache entry, its bound declaration). The c4/d4 profiles: the record's first touch (its cache entry and host shader)
// was the fast path's hottest load, N&B making a shader object per mesh. Prefetches only: an address that is not one of
// our records (a guest shader set up in place) fetches lines of guest memory for nothing.
void PrefetchShaderRecordAt(u32 shader_va);
void PrefetchShaderBehind(u32 shader_va);

// Drops the host side of an in-place guest shader object, if it has one.
// Requires State.mutex.
void ReleaseGuestShaderLocked(u32 shader_va);

// blur-nx (2026-11-13, #13's fix, banjo_renut_deferred_narrow): the cache entry of the in-place shader of 'kind' last
// registered at 'shader_va' (XGRegisterVertexShader/PixelShader), for a capture made on a game thread (the render
// thread's own map, FindShaderLocked's, is not read there). False when no such shader is registered there; '*entry' is
// null when the shader cache lacks it. ForgetInPlaceShader: the object's D3DResource_Destroy. Either is called after
// the render-thread item that makes the same change to the render thread's map is queued, so a capture that sees the
// change is queued after that item.
bool InPlaceShaderEntry(u32 shader_va, RecordKind kind, const ShaderCacheEntry **entry);
void ForgetInPlaceShader(u32 shader_va);
// nfsmw-nx (2026-12-09, docs/motor-base-plan.md): the host side of the shader object at 'shader_va' from its container
// (virtual part, then physical part, in one piece), as XGRegister*Shader's hooks give it (d3d/hooks/shader.cpp). NFSMW's
// layer calls it where the game creates a shader (src/nfsmw_motor/shaders.cpp). Any thread; the record is made on the
// render thread, in order with the draws.
void RegisterGuestShaderContainer(u32 shader_va, const uint8_t *container, bool pixel);
void NoteInPlaceShader(u32 shader_va, RecordKind kind, const ShaderCacheEntry *entry);  // RegisterGuestShader's

// Fills a declaration's host input layout and layout hash from its elements.
void BuildDeclarationLayout(VertexDeclarationRecord &declaration);

// Ports 624 and 1088 (renut_guest_declaration_read, d3d/hooks/shader.cpp): the record of a vertex declaration the game laid
// out in its own memory, by its elements as they are now; null when it is none (or the key is off). Any thread; the records
// live for the run.
const VertexDeclarationRecord *GuestDeclaration(u32 declaration_va);
// Port 1183 (renut_declaration_at_draw; render/own_declaration_rule.h): whether the game has shown a declaration of its
// own; the number of the one set on the device now, for DrawCall::own_declaration (0: none of the game's own); and the
// record of a draw's number, or with none the one at 'declaration_va' as it is now.
extern std::atomic<bool> g_own_declarations_seen;
u32 OwnDeclarationNow(u32 device_va);
const VertexDeclarationRecord *OwnDeclaration(u32 number, u32 declaration_va);

// The vertex shader's fetch declaration (see ShaderRecord::fetch_declaration).
// Requires State.mutex.
const VertexDeclarationRecord *ShaderFetchDeclarationLocked(ShaderRecord &vs);

// S4ep2-XBLA-nx (s4ep2_merge_shader_inputs, d3d/hooks/shader.cpp): the device's declaration plus, for each vertex shader
// input it has no element for (same usage and index), the element the shader's own vfetch describes (its stream, offset
// and format). The draw paths call it only with the key on (render/draw.cpp S4ep2MergeShaderInputsOn). Requires
// State.mutex.
const VertexDeclarationRecord *DeclarationWithShaderInputsLocked(const VertexDeclarationRecord *declaration,
                                                                 ShaderRecord &vs);

// The shader's host object, building it on first call. nullptr if the shader
// is missing from the cache or creation failed. Requires State.mutex.
plume::RenderShader *GetHostShader(ShaderRecord *shader);
// banjo-nx (2026-10-27, render thread night): the built host shader read inline (GetHostShader's first answer, under the
// same rule: only GetHostShader sets 'host', and the draws that read it hold State.mutex); the call otherwise.
[[gnu::always_inline]] inline plume::RenderShader *HostShaderOf(ShaderRecord *shader) {
  if (shader && shader->entry)
    if (plume::RenderShader *host = shader->host)
      return host;
  return GetHostShader(shader);
}

// Free a record's GPU objects (deferred past in-flight frames) and the record.
void DestroyShaderRecord(ShaderRecord *shader);
void DestroyVertexDeclarationRecord(VertexDeclarationRecord *declaration);

} // namespace renut::gpu
