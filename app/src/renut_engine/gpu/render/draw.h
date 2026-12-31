/**
 * @file    gpu/render/draw.h
 * @brief   Guest draws, clears and resolves, recorded from the D3D device's
 *          state at the time of the call.
 *
 * The hooked D3D entry points hand over the call's arguments; everything else
 * (bound shaders, declaration, streams, textures, render targets, render state
 * and constants) is read from a snapshot of the guest D3DDevice, which the
 * game's Set* calls and inline state writes keep current: taken at the call
 * (queued.h) or when a command buffer recorded it. These run on the render
 * thread (render_thread.h) and require State.mutex.
 */
#pragma once

#include <cstring>  // SameWords

#include <string>

#include <cstdint>
#include <memory>  // sasrt-nx (2026-12-02): SasrtKickCopies
#include <utility>  // sasrt-nx (2026-12-03): SasrtKickFetchRanges
#include <vector>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"  // pgr4-nx (2026-12-09): RENUT_SWITCH_HOT
#include "renut_engine/gpu/render/pass_state.h"  // port 1628

struct ShaderCacheEntry;  // banjo-nx (2026-10-27): ShaderSortableByHash

namespace renut::gpu {

// banjo-nx (2026-10-19, render-thread proposal 1, banjo_renut_store_cards): whether no page of the guest range at
// 'data' (physical memory, through any of its views) was written since interval 'proven' (CardsInterval at the time),
// reading and clearing its cards as the vertex copies' proof does; and the current interval (one per kick).
bool GuestRangeCardsClean(const u8 *data, size_t bytes, uint64_t proven);
// Port 2024: whether every page of it was written since then (the same reading of its cards).
bool GuestRangeRewritten(const u8 *data, size_t bytes, uint64_t proven);
uint64_t CardsInterval();
// tabletennis-nx (2026-12-29): the first of the physical pages 'page'..'last' (below 0x20000) that a check of the cards found
// written in interval 'since' or later, or last + 1. Only as new as the last GuestRangeCardsClean over them.
uint32_t NextPageWritten(uint32_t page, uint32_t last, uint32_t since);

struct DrawCall {
  u32 primitive = 0;  // D3DPRIMITIVETYPE (Xenos primitive type)
  // Non-indexed: 'count' vertices from start_vertex.
  // Indexed: 'count' indices from start_index; vertex = base_vertex + index.
  bool indexed = false;
  u32 start_vertex = 0;
  u32 count = 0;
  i32 base_vertex = 0;
  u32 start_index = 0;

  // DrawIndexedTessellatedVertices: 'primitive' is a patch type (triangle or
  // quad patches), base_vertex the first patch and 'count' the patch count;
  // in adaptive mode the indices from start_index on are the patches' edge
  // tessellation factors. Drawn as one instance per patch
  // (renutVertexRegisters in shader_common.h).
  bool tessellation = false;
  // Port 1183 (own_declaration_rule.h): the number of the vertex declaration of the game's own set when the draw was made
  // (resources.h OwnDeclaration), 0: none, or not taken. In the padding before the pointers.
  u32 own_declaration = 0;

  // Draw*UP / Begin*Vertices: stream 0 comes from here instead of its fetch
  // constant, and indices (when indexed) from up_indices: copies the renderer
  // owns, taken when the game's data was complete (queued.h).
  const u8 *up_vertices = nullptr;
  u32 up_stride = 0;
  u32 up_vertex_count = 0;
  const u8 *up_indices = nullptr;
  bool up_indices_32 = false;
};
static_assert(sizeof(DrawCall) == 64);  // port 1183: no larger than before it

// Reads the guest vertex buffers (and vertex fetch buffers) the draws recorded
// since the last call use into their host copies. Draws leave the reads for
// the device's KickOff, which calls this, as the GPU reads them only once the
// ring is kicked; the game may write them after the draw call until then.
// Also before the command list is submitted.
void FlushVertexFillsLocked();
// sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies; draw.cpp): the dynamic vertex streams copied at the kick for
// frames ahead. Game thread: SasrtNoteKickStreams at a draw's capture, SasrtTakeKickCopies at QueueKickFlush; render
// thread: SasrtSetKickCopies around the kick's flush, SasrtKickCopiesFrame once a frame.
struct SasrtKickCopies;
void SasrtNoteKickStreams(const u8 *device_bytes);
// pgr4-nx (2026-12-10, the game thread's host code): whether SasrtNoteKickStreams does anything this run (its key,
// latched): the delta chain asks once at each rebase and calls it only then, not at every draw's capture.
bool SasrtKickNotesOn();
// Port 1175 (mf2_nx; draw.cpp): whether vertex shaders are to keep their position's program (ShaderRecord::position).
bool CoverProofWanted();
bool CoverProofTakes();  // renut_handover_cover_proof itself, on a renderer with the hand-over
bool RestoreExchangeWanted();  // port 1181 (mf2_nx): ShaderRecord::texcoord0 and copies_fetch too
bool CopyScanWanted();         // port 1533: those fields are to be read (the exchange, or its census)
bool UnseenPassesWanted();     // port 1538: ShaderRecord::unseen too
bool UnreadTexturesWanted();   // port 1549: ShaderRecord::unseen and unread_ask
bool AlphaProofWanted();       // port 1547: HostTexture::alpha_*
struct StraightShader;
std::shared_ptr<const StraightShader> StraightShaderWanted(const u8 *container);  // ports 1547 and 1978: ShaderRecord::straight; null: nobody asks for it
struct PixelProgram;
void NoteUnseenShader(const PixelProgram *p);  // port 1544: a shader scanned for it (null: neither a blur nor a mix)
std::string UnseenPassesReport();              // its 10 s line; empty with the key off
// sasrt-nx (2026-12-03, the vertex explosions at frames ahead 1, parts 1 and 2): the vertex fetch constants noted are
// 64-95: those UploadVertexFetchData fetches from (64 + bit: the data the vertex shaders read by address, bone palettes
// and instance data) as well as the streams' (78-95, d3d::kFirstVertexFetchIndex on). And the replayed recordings' draws:
// a recording thread collects each recorded draw's vertex fetch ranges (SasrtKickFetchRanges) in its recording; the game
// thread notes them all at each run of it (SasrtNoteKickRanges), as SasrtNoteKickStreams notes a draw captured directly.
// Port 536's keys: sasrt_renut_kick_fetch_notes (the 64-95 rule; off: the bound streams only) and
// sasrt_renut_kick_recording_notes (the recordings; SasrtKickRecordingNotesOn: it and the kick copies on).
bool SasrtKickRecordingNotesOn();
constexpr u32 kSasrtKickFetchFirst = 64, kSasrtKickFetchSlots = 32;
u32 SasrtKickFetchRanges(const u8 *device_bytes, std::pair<u32, u32> *out);  // out: kSasrtKickFetchSlots entries
void SasrtNoteKickRanges(const std::pair<u32, u32> *ranges, size_t count);
std::shared_ptr<SasrtKickCopies> SasrtTakeKickCopies();
void SasrtSetKickCopies(std::shared_ptr<SasrtKickCopies> copies);
void SasrtKickCopiesFrame();

// banjo-nx (2026-10-27, record-time translation): a texture fetch slot's guest
// extent (TextureGuestExtent: the base level's pages and bytes, the mip chain's), worked out by the recording threads
// (command_buffers.cpp NewOp) for the slots whose fetch words an op changed, kept per replay depth by Replay, and read
// by the fast path's export check instead of a table of answers by fetch words (render/draw.cpp FastExportReads).
struct SlotExtent {
  u32 pages[2], sizes[2];
};
struct DrawSlotExtents {
  u32 mask = 0;  // slots whose extent is known (bit r)
  SlotExtent slot[d3d::kTextureFetchSlots];
};
// Set by Replay around a replayed draw whose device's texture slots it has the extents of; null otherwise.
extern const DrawSlotExtents *g_draw_slot_extents;
bool RecordExtentsOn();

// banjo-nx (2026-10-27, the user's Phase A: resources resolved when bound, Unleashed's model where N&B allows it).
// The recording threads (command_buffers.cpp NewOp) resolve each texture slot whose address or fetch words an op
// changed to a texture object (its guest header's address and words at that moment; made on first use, shared by every
// draw that binds it), and take a draw's index buffer header words; Replay keeps them per replay depth; the render
// thread's draw reads one object per texture (render/draw.cpp FillTextures) and no guest header.
struct TextureObject;
// Any thread: the object of (va, header words), made on first use; null when the table is full (the draw then takes
// the path without objects).
TextureObject *FindTextureObject(u32 va, const u32 header[6]);
// banjo-nx (2026-10-27, geometry objects): a stream source's object by what its whole copy is resolved from (the
// stream's fetch words, its source's address, the stride byte | stream << 8, the source header's first two Format
// words), an index buffer's by its header's Common, Address and Size: the recording threads' lookups (thread-safe,
// made on first use, null when full). The render thread keeps each one's resolved copy (render/draw.cpp).
struct GeometryObject;
GeometryObject *FindStreamObject(const u32 key[6]);
GeometryObject *FindIndexObject(const u32 key[3]);
bool GeometryObjectsRecorded();  // banjo_renut_geometry_objects (the recording's side)
// banjo-nx (2026-10-28, total CPU: the recording threads' lookups): the same lookups in two steps, so a caller with
// several takes their table lines together (the misses overlap): ...Hash gives the key's hash and fetches the line of
// its first table slot, ...At looks the key up from that hash.
uint64_t TextureObjectHash(u32 va, const u32 header[6]);
TextureObject *FindTextureObjectAt(uint64_t hash, u32 va, const u32 header[6]);
uint64_t StreamObjectHash(const u32 key[6]);
GeometryObject *FindStreamObjectAt(uint64_t hash, const u32 key[6]);
uint64_t IndexObjectHash(const u32 key[3]);
GeometryObject *FindIndexObjectAt(uint64_t hash, const u32 key[3]);
bool LookupTablesOn();  // banjo_renut_record_lookups (command_buffers.cpp RecordResources' batched lookups and memos)
// banjo-nx (2026-10-28, ARM audit): Replay's stream, a stage further for the resources: an object's lines the draw reads
// (a geometry object's key line and answers, a texture object's answer lines), an op ahead; then, at the op's own
// ApplyResources (its answers came an op before), the lines of the copies its current answers name, which
// GeometryObjectsHit's proof reads first (ProveCopyRange's first load of the index copy was 1.45 % of the render thread
// in the c4 console run: a miss at nearly every draw). Prefetches only.
void PrefetchGeometryObject(const GeometryObject *o, bool index);
void PrefetchTextureObject(const TextureObject *o);
void PrefetchGeometryCopies(const GeometryObject *o, bool index);
// banjo-nx (2026-11-21, A/B 181): the store cards and page serial PagesClean reads first for a range at this physical
// offset (PrefetchCards' lines), and the offset PhysicalOf gives for AddressPtr(address) (UINT32_MAX: no cards there).
// Replay takes them from a record's header words alone (PrefetchRecordCards). Prefetches only.
void PrefetchCardsAt(u32 offset);
// pgr4-nx (2026-12-08, A/B 513): the lines PagesClean reads for the physical pages [page, page + pages): each view's
// cards and the serial groups, at the range's first and last 64 pages (a texture's guest extent). Prefetches only.
void PrefetchCardRange(u32 page, u32 pages);
// banjo-nx (2026-11-21, batch 2's cache-warming helper): whether 'o' is one of the geometry objects' pool (the helper on
// another core reads an object only then: the pool is never freed).
bool GeometryObjectPooled(const GeometryObject *o);
u32 CardOffsetOfAddress(u32 address);
// banjo-nx (2026-10-28, ARM audit): kWords 32-bit words equal, as 64-bit loads, XORs and ORs with one test at the end (a
// memcmp of a constant size is a call or a compare and branch a piece).
template <u32 kWords>
[[gnu::always_inline]] inline bool SameWords(const u32 *a, const u32 *b) {
  uint64_t diff = 0;
  u32 i = 0;
  for (; i + 2 <= kWords; i += 2) {
    uint64_t x, y;
    std::memcpy(&x, a + i, 8);
    std::memcpy(&y, b + i, 8);
    diff |= x ^ y;
  }
  if constexpr (kWords % 2 != 0)
    diff |= a[kWords - 1] ^ b[kWords - 1];
  return diff == 0;
}
struct DrawResources {
  TextureObject *slot[d3d::kTextureFetchSlots] = {};
  u32 mask = 0;  // slots whose object the recording gave (bit r)
  u32 ib[3] = {};  // the index buffer header's Common, Address, Size when the draw was recorded
  bool ib_valid = false;
  // The vertex buffer headers' first two Format words (CPU base, size) of the draw's bound stream sources (bit s).
  u32 vb_mask = 0;
  u32 vb[16][2] = {};
  // banjo-nx (2026-10-27, geometry objects, banjo_renut_geometry_objects): the draw's stream sources' objects (bit s of
  // obj_mask) and its index buffer's (FindStreamObject, FindIndexObject), when the recording made them.
  u32 obj_mask = 0;
  GeometryObject *streams[16] = {};
  GeometryObject *index_obj = nullptr;
};
// Set by Replay around a replayed draw; null otherwise (and with banjo_renut_resource_objects off, A/B 45).
extern const DrawResources *g_draw_resources;
bool ResourceObjectsOn();

// banjo-nx (2026-10-27, the user's shadow-caster culling; banjo_renut_shadow_cull_indices, 0 = off by default; NOT
// pixel-identical): whether Replay skips this draw: a draw of at most that many indices (or vertices) that writes depth
// only, into a square depth target (the shadow maps; the scene's depth has the screen's shape). Replay's device image.
bool ShadowCasterCulledLocked(const u8 *device_state, const DrawCall &call);
u32 ShadowCullIndices();

// The float constants of a replayed draw: the groups of four registers its
// command buffer had set by the draw (m_Pending bit 63 - group) are in the
// draw's snapshot, the rest are the running device's.
struct ReplayConstants {
  const u8 *running = nullptr;
  uint64_t vs_set = 0, ps_set = 0;
  // Groups written since the last draw of this replay that uploaded its
  // constants (same bit order), which only those need comparing: Replay
  // gathers each op's writes, the upload consumes them. 'replay' tells
  // replays apart (0: unknown, compare everything); within one the running
  // device is the same.
  uint64_t *vs_dirty = nullptr, *ps_dirty = nullptr;
  uint64_t replay = 0;
  // banjo-nx (2026-10-28, banjo_renut_replay_group_pointers): where each set group's bytes are (128 pointers: the
  // vertex shader's 64 groups, then the pixel shader's; into the recording's arena, or the device image after a sorted
  // run), instead of the device image; null: the image.
  const u8 *const *groups = nullptr;
};
// banjo-nx (2026-10-28, banjo_renut_replay_group_pointers_verify): set by Replay (the image kept as well); the reads
// that found other bytes than the image's (the 10 s "recording from marks" line).
extern bool g_group_pointers_verify;
extern uint64_t g_group_pointer_reads, g_group_pointer_differ;

// A draw from a device state snapshot (kDeviceSnapshotSize bytes laid out as
// the guest D3DDevice). Without 'replay', every float constant is the
// snapshot's.
bool DrawStateLocked(const u8 *device_state, const DrawCall &call,
                     const ReplayConstants *replay = nullptr);
void AskMeshObject(const u8 *device_state, const DrawCall &call);  // port 1831: a hint for the draw about to be made

// banjo-nx (2026-11-23, the Nutty Acres GPU work, banjo_renut_tile_twin_merge; render/draw.cpp): set by
// backend/queued.cpp around the draw of an upper predicated tile whose twin for the lower tile came with it: that twin's
// device and call. DrawStateLocked draws the first over both tiles' rows when it can, and then sets 'merged' (the twin
// is then not drawn); else it draws it alone, as before. Render thread.
struct TileTwin {
  const u8 *device_b = nullptr;
  DrawCall call_b{};
  bool active = false;
  bool merged = false;
};
extern TileTwin g_tile_twin;
bool TileTwinMergeOn();

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_chain_reuse): set by backend/queued.cpp around a draw of its delta chain
// (banjo_renut_snapshot_deltas): the device chunks that changed since the chain's previous draw. The chain's chunks: the
// 30 of 64 bytes before the float constants (device bytes 0-1919), then the bool constants on: banjo-nx (N&B's
// 12,720-byte snapshot on title update 3) 41 (10112-12719, the last one 48 bytes); SA2 47 (10112-13087). 'seq' numbers the chain's draws (consecutive, from 2; a whole copy marks every chunk); 0 for
// any other draw. A memo of a draw's derived state is valid for the next draw when its seq is the memo's + 1 and none
// of the chunks it reads changed.
// banjo-nx (2026-10-26, Unleashed-style step 1): 'fields', the device fields that changed since the previous draw
// (DrawField bits), found by the recording threads word by word (command_buffers.cpp NewOp) or from the chain's chunks
// (queued.cpp): what a piece of the draw's state reads, by field, so a piece whose fields did not change keeps the
// previous draw's answer (Unleashed's dirty states).
enum DrawField : u32 {
  kFieldFetch = 1u << 0,        // the texture fetch constants, 0x480-0x6EF (banjo-nx 2026-10-27: the vertex ones apart)
  kFieldBools = 1u << 1,        // the bool and integer constants and the clip planes, 0x2780-0x287F
  kFieldDest = 1u << 2,         // the destination packet, 0x2880-0x28BF
  kFieldViewPackets = 1u << 3,  // the window, values and control packets, 0x28C0-0x2967
  kFieldMisc = 1u << 4,         // the other packets, 0x2968-0x2A7F but 0x29C0
  kField29C0 = 1u << 5,         // the word ComputeViewport reads at 0x29C0
  kFieldUnread = 1u << 6,       // 0x2A80-0x2E03: the private words no draw reads
  kFieldPrivate = 1u << 7,      // the private render state, 0x2E04-0x2F07 but the declaration
  kFieldDecl = 1u << 8,         // the vertex declaration, 0x2E30
  kFieldTail = 1u << 9,         // the rest: 0x2F08-0x309B, 0x3170-0x318B, 0x31A4-0x31AB
  kFieldIndex = 1u << 10,       // the index buffer, 0x309C
  kFieldTargets = 1u << 11,     // the render targets and the depth surface, 0x30A0-0x30B3
  kFieldStreams = 1u << 12,     // the stream sources and strides, 0x30B4-0x3107
  kFieldTexWords = 1u << 13,    // the texture words, 0x3108-0x316F
  kFieldScissor = 1u << 14,     // SetScissorRect's RECT, 0x318C-0x319B
  kFieldShaders = 1u << 15,     // the pixel and vertex shaders, 0x319C-0x31A3
  kFieldPredication = 1u << 16, // the predication, 0x31AC
  // banjo-nx (2026-10-27, render thread night): the vertex fetch constants, 0x6F0-0x77F, apart from the texture ones: a
  // draw of another mesh changes its streams' fetch constants (72-77 % of the draws), which made every such draw take
  // its textures again as if a texture had changed (Unleashed's dirty flags are per object).
  kFieldVertexFetch = 1u << 17,
  kFieldsAll = (1u << 18) - 1,
};
// culdcept-nx (2026-11-19): the device's own vertex declaration (the one SetFVF builds inside the device:
// kDeviceDeclarationOffset in draw.cpp, its elements from +52, at most 15 of 12 bytes). A new FVF rewrites it in place,
// the declaration word at kDeviceOffsetVertexDeclaration keeping its address, so its bytes count as the declaration
// too: the fast draw kept the draw before's vertex layout for Culdcept Saga's board panels (FVF quads), which then drew
// wrong or not at all on deko3d (found with a field-forcing bisection in Ryujinx: forcing kFieldDecl alone brought them
// back).

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, docs/motor-base-plan.md): Need for Speed: Most Wanted's device (d3d_nfsmw.h). No declaration
// inside the device (NFSMW's SetFVF is not Katamari's), so no own-declaration bytes. The fields by NFSMW's offsets:
// the constants where Katamari has them; the register packets 0x440 further on; the vertex shader's copy
// after the pixel shader (+12948: d3d_nfsmw.h MirrorVertexShader); the private words between the integer constants and the
// packets unread but the blocks byte (ZPass, tiling), the declaration and the API blend state; the viewport (D3DVIEWPORT9,
// +12808) with the packets ComputeViewport reads; the user clip planes (+12848) with the bools, as Katamari's
// (m_ClipPlanes at 0x2820 there).
constexpr u32 kDeviceOwnDeclarationBegin = 0, kDeviceOwnDeclarationEnd = 0;
constexpr u32 FieldOfOffset(u32 at) {
  if (at < 0x480)
    return 0;
  if (at < 0x6F0)
    return kFieldFetch;
  if (at < 0x780)
    return kFieldVertexFetch;
  if (at < 0x2780)
    return 0;  // the float constants: by group (m_Pending)
  if (at < 0x2820)
    return kFieldBools;
  if (at >= d3d::kDeviceOffsetBlocks && at < d3d::kDeviceOffsetBlocks + 4)
    return kFieldPrivate;
  if (at < d3d::kDeviceOffsetVertexDeclaration)
    return kFieldUnread;
  if (at < d3d::kDeviceOffsetVertexDeclaration + 4)
    return kFieldDecl;
  if (at < 0x2CC0)
    return kFieldPrivate;  // the API blend state (+11448) among them
  if (at < 0x2D00)
    return kFieldDest;
  if (at < 0x2DA8)
    return kFieldViewPackets;
  if (at >= d3d::kDeviceOffsetVtxCntl && at < d3d::kDeviceOffsetVtxCntl + 4)
    return kField29C0;
  if (at < 0x2EB0)
    return kFieldMisc;
  if (at < d3d::kDeviceOffsetIndexBuffer)
    return kFieldTail;
  if (at < d3d::kDeviceOffsetRenderTargets)
    return kFieldIndex;
  if (at < d3d::kDeviceOffsetStreamSources)
    return kFieldTargets;
  if (at < d3d::kDeviceOffsetTextures)
    return kFieldStreams;
  if (at < d3d::kDeviceOffsetTextures + 4 * d3d::kTextureFetchSlots)
    return kFieldTexWords;
  if (at < d3d::kDeviceOffsetScissorRect)
    return kFieldViewPackets;  // the viewport
  if (at < d3d::kDeviceOffsetClipPlanes)
    return kFieldScissor;
  if (at < d3d::kDeviceOffsetClipPlanes + 6 * 16)
    return kFieldBools;
  if (at < d3d::kDeviceOffsetVertexShader + 4)
    return kFieldShaders;
  if (at < d3d::kDeviceOffsetPredication)
    return kFieldTail;
  if (at < d3d::kDeviceOffsetPredication + 4)
    return kFieldPredication;
  return kFieldTail;  // the ZPass word (+12964)
}
static_assert(d3d::kDeviceOffsetBlocks >= 0x2820 && d3d::kDeviceOffsetBlocks < d3d::kDeviceOffsetVertexDeclaration &&
              d3d::kDeviceOffsetVertexDeclaration < 0x2CC0 && d3d::kDeviceOffsetVtxCntl == 0x2E00 &&
              d3d::kDeviceOffsetTextures + 4 * d3d::kTextureFetchSlots == d3d::kDeviceOffsetViewport &&
              d3d::kDeviceOffsetViewport < d3d::kDeviceOffsetScissorRect &&
              d3d::kDeviceOffsetClipPlanes + 6 * 16 == d3d::kDeviceOffsetPixelShader &&
              d3d::kDeviceOffsetPredication + 8 == d3d::kDeviceSnapshotSize);
#else
constexpr u32 kDeviceOwnDeclarationBegin = d3d::kDeviceOffsetOwnDeclaration,  // port 1099: d3d.h has the numbers
              kDeviceOwnDeclarationEnd = kDeviceOwnDeclarationBegin + 52 + 15 * 12;
constexpr u32 FieldOfOffset(u32 at) {
  if (at < 0x480)
    return 0;
  if (at >= kDeviceOwnDeclarationBegin && at < kDeviceOwnDeclarationEnd)
    return kFieldDecl | kFieldTail;
  if (at < 0x6F0)
    return kFieldFetch;
  if (at < 0x780)
    return kFieldVertexFetch;
  if (at < 0x2780)
    return 0;  // the float constants: by group (m_Pending)
  if (at < 0x2880)
    return kFieldBools;
  if (at < 0x28C0)
    return kFieldDest;
  if (at < 0x2968)
    return kFieldViewPackets;
  if (at >= 0x29C0 && at < 0x29C4)
    return kField29C0;
  if (at < 0x2A80)
    return kFieldMisc;
  // Title update 3's CDevice (banjo-nx 2026-10-29): 4 bytes more from 0x2AC0 and 8 from 0x2E30 (the base's 0x2E2C),
  // the same from 0x3390 (d3d.h); the base's boundaries in the comments of DrawField moved with their fields.
  if (at < d3d::kDeviceOffsetPrivateStates)
    return kFieldUnread;
  if (at >= d3d::kDeviceOffsetVertexDeclaration && at < d3d::kDeviceOffsetVertexDeclaration + 4)
    return kFieldDecl;
  if (at < d3d::kDeviceOffsetPrivateStatesEnd)
    return kFieldPrivate;
  if (at < d3d::kDeviceOffsetIndexBuffer)
    return kFieldTail;
  if (at < d3d::kDeviceOffsetRenderTargets)
    return kFieldIndex;
  if (at < d3d::kDeviceOffsetStreamSources)
    return kFieldTargets;
  if (at < d3d::kDeviceOffsetTextures)
    return kFieldStreams;
  if (at < d3d::kDeviceOffsetTextures + 4 * d3d::kTextureFetchSlots)
    return kFieldTexWords;
  if (at < d3d::kDeviceOffsetScissorRect)
    return kFieldTail;
  if (at < d3d::kDeviceOffsetPixelShader)
    return kFieldScissor;
  if (at < d3d::kDeviceOffsetVertexShader + 4)
    return kFieldShaders;
  if (at < d3d::kDeviceOffsetPredication)
    return kFieldTail;
  return kFieldPredication;
}
#endif  // NFSMW_MOTOR_BASE
// The fields of a run of device bytes.
constexpr u32 FieldsOfRange(u32 at, u32 size) {
  u32 fields = 0;
  for (u32 w = at & ~3u; w < at + size; w += 4)
    fields |= FieldOfOffset(w);
  return fields;
}

struct ChainHint {
  uint64_t seq = 0;
  uint64_t changed[2] = {};
  u32 fields = kFieldsAll;  // banjo-nx (2026-10-26)
  // pgr4-nx (2026-12-07, diagnostics: renut_material_classes with renut_steady_census): the material key without the clip
  // planes and targets changed at this draw, and was met in the last four frames (a per-material pool's hit).
  bool census_material_changed = false, census_material_met = false;
  // banjo-nx (2026-10-28, host packets): the replayed op's packet key (its whole device state and the call's primitive
  // kind; guest/command_buffers.cpp PacketKeyOf), 0 when it has none (an immediate draw, keys off).
  uint64_t packet_key = 0;
};
// banjo-nx (2026-10-28, host packets): a packet's first lines asked for (the replay, an op ahead); and every packet
// dropped (a shader or declaration record or a host shader went: render/draw.cpp g_packet_epoch).
void PrefetchHostPacket(uint64_t key);
void InvalidateHostPacketsLocked();
// Port 1760: whether a vertex shader's host may read the number of its vertex (gl_VertexID): true where that is not known (not deko3d).
bool HostMayReadVertexId(const plume::RenderShader *host);
// Port 1814 (2026-12-27): what every queued draw writes or asks on the renderer's side around its DrawStateLocked, on one line: it lay on five
// (the hint, the two numbers, the count, the switches), and with no render thread (renut_direct) the game's code has pushed them out of
// the L1 between two draws. The render thread's alone, but for the 10 s line, which takes the count.
struct alignas(64) DrawSide {
  ChainHint hint;                     // g_chain_hint
  uint64_t seq_last = 1;              // NextChainSeq
  uint64_t chain_seq = 0;             // backend/queued.cpp g_chain_seq: the chain's last draw
  std::atomic<uint32_t> draws{0};     // CountImmediateDraw
  uint8_t hand_over = 0;              // backend/queued.cpp HandOverSwitches: 0: not asked in this A/B half (ResetDrawSwitches)
};
static_assert(sizeof(ChainHint) == 40 && sizeof(DrawSide) == 64);
inline DrawSide g_draw_side;
inline constexpr ChainHint &g_chain_hint = g_draw_side.hint;
// 2026-10-20 (CountDrawSource's 0 before port 1814): a draw from a device copy queued by the game thread, not a replay's.
inline void CountImmediateDraw() {
  g_draw_side.draws.store(g_draw_side.draws.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
// banjo-nx (2026-10-20): the next ChainHint::seq, shared by every producer of hints (backend/queued.cpp's delta chain,
// guest/command_buffers.cpp's replays): a producer whose number is not its previous one + 1 had another draw in between
// and marks every chunk changed. banjo-nx (2026-10-27, render thread night): inline (a call into draw.cpp a draw).
// ssasr-nx (2026-11-27, batch 5 N6): a cache line of its own. The render thread adds to it at every delta it applies
// (backend/queued.cpp); the linker had put it on the line of render_thread.cpp's g_wake_batch and g_notify_idle, which
// every push on the game thread reads (the console's 5B profile: 14 samples on that load in QueuePrefetchedPlain).
// Port 1814: on DrawSide's line, which no push reads. (The first hint is 2.)
inline uint64_t NextChainSeq() { return ++g_draw_side.seq_last; }
constexpr u32 kChainHeadChunks = 30;
constexpr u32 kChainTailBegin = 10112;
// The chain chunk of a device byte outside the float constants.
constexpr u32 ChainChunkOf(u32 device_offset) {
  return device_offset < kChainTailBegin ? device_offset / 64 : kChainHeadChunks + (device_offset - kChainTailBegin) / 64;
}
// Whether any chunk of device bytes [First, Last] changed (both outside the float constants, on the same side).
// banjo-nx (2026-10-26): the chunks as a mask made at compile time, one AND a word (a loop over the chunks before, a
// test and a branch each, at every check of every draw).
struct ChainMask {
  uint64_t m[2] = {};
};
constexpr ChainMask ChainMaskOf(u32 first, u32 last) {
  ChainMask r{};
  for (u32 c = ChainChunkOf(first); c <= ChainChunkOf(last); ++c)
    r.m[c / 64] |= uint64_t(1) << (c % 64);
  return r;
}
// banjo-nx (2026-10-26): the fields of each chain chunk, and of a chain's changed chunks (coarse: a chunk's fields).
struct ChainFieldTable {
  u32 f[128];
};
constexpr ChainFieldTable MakeChainFieldTable() {
  ChainFieldTable t{};
  for (u32 c = 0; c < 128; ++c) {
    const u32 at = c < kChainHeadChunks ? c * 64 : kChainTailBegin + (c - kChainHeadChunks) * 64;
    t.f[c] = at < d3d::kDeviceSnapshotSize ? FieldsOfRange(at, 64) : 0;
  }
  return t;
}
inline constexpr ChainFieldTable kChainFieldTable = MakeChainFieldTable();
inline u32 ChainFields(const uint64_t changed[2]) {
  u32 fields = 0;
  for (u32 w = 0; w < 2; ++w)
    for (uint64_t bits = changed[w]; bits; bits &= bits - 1)
      fields |= kChainFieldTable.f[w * 64 + u32(__builtin_ctzll(bits))];
  return fields;
}

template <u32 First, u32 Last>
inline bool ChainChanged(const ChainHint &h) {
  constexpr ChainMask m = ChainMaskOf(First, Last);
  static_assert(First <= Last && (Last < kChainTailBegin || First >= kChainTailBegin));
  return ((h.changed[0] & m.m[0]) | (h.changed[1] & m.m[1])) != 0;
}

struct ClearRect {
  i32 x1, y1, x2, y2;
};

// Predicated tiling (D3DDevice_BeginTiling .. EndTiling): the tile rects, in
// screen space; count 0 ends tiling. A draw predicated to one tile
// (d3d::kDeviceOffsetPredication) is set up for that tile's EDRAM, which the
// GPU resolves to the tile's rect: the host cuts it to the rect, offsetting
// it there unless its viewport spans the screen (see ComputeViewport).
void SetTilesLocked(const ClearRect *rects, u32 count);

// Port 1061 (clos2-nx, 2026-12-26, renut_resolve_strips_whole): the strips the next ResolveTargetsLocked's clear was joined from
// (backend/queued.cpp JoinClear), 'rects' alive until the call with 0: what a clear wipes elsewhere in the EDRAM is asked for
// each strip, as before the join (on the console every tile is the same EDRAM: the union is more of it than any strip filled).
void SetClearStripsLocked(const ClearRect *rects, u32 count);

// The predication mask of the RunCommandBuffer being replayed, which the
// replayed draws' own masks narrow; ~0 outside a replay. Returns the previous.
u32 SetReplayPredicationLocked(u32 mask);

// D3DDevice_ClearF. flags: 0x1-0x8 render targets 0-3, 0x10 depth, 0x20 stencil.
void ClearStateLocked(const u8 *device_state, u32 flags, const ClearRect *rect,
                      const float color[4], float depth, u32 stencil);

// D3DDevice_Resolve. flags & 7: source (0-3 render target, 4 depth);
// 0x100 clear the color target after, 0x200 clear depth/stencil after.
// 'dest_format': the destination header's fetch constant when the resolve was
// issued, or nullptr to read the header now.
struct HostTexture;
struct ShaderRecord;  // port 1603: guest/resources.h

// banjo-nx (2026-10-19, banjo_renut_depth_words_lazy): 'dest' (a depth resolve destination) is read through its words:
// writes them now if its last resolve did not (from the unchanged source), and from now on at every resolve.
void EnsureDepthWordsLocked(HostTexture &dest);
// Port 937 (mua2-nx, 2026-12-08, mua2_renut_lut_readback, draw.cpp): a colour resolve destination at this base page is read as a
// texture of another dimension (MUA2's 1024x32 colour-grading LUT sampled as 32x32x32): its resolves are copied back
// to guest memory from now on.
void NoteLutAliasPage(u32 base_page);
// Port 2024: Renut itself writes the resolves into the memory at this base page (port 937's tables, 1320's, the read-backs of
// 16 KB or more): what the store cards say there is not the CPU's.
bool ResolvesCopiedBackAt(u32 base_page);
struct TextureFetch;
// Port 2024: the fetch constant of the texture header at 'texture_va' as it is now; false when its memory is gone.
bool TextureHeaderNow(u32 texture_va, TextureFetch &fetch);
// Port 1320 (renut_reinterpreted_resolves, draw.cpp): the colour resolve destination 'dest' (level 'level' of the texture 'fetch'
// describes) lies where a texture of another format is being made from guest memory: its content is copied back there, and its
// later resolves are. Records a copy: a caller inside a draw has not begun the draw's framebuffer yet.
void ReadBackReinterpretedLocked(HostTexture &dest, const TextureFetch &fetch, u32 level);
// renut-ultimate (2026-11-13, sasrt-nx's resolve project R1, sasrt_gpu_diag_depth_words): the 10 s line's text (empty
// with the key off); it starts the counts again.
std::string DepthWordsCensusReport();
// Late depth resolves (renut_depth_resolve_late, A/B 1021; draw.cpp "Late depth resolves"): the key, for the queue (its held
// clears of a multisampled target are joined when a depth resolve of that target is held with them).
bool DepthResolveLateOn();
// vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread): a depth resolve destination is read (sampled, or
// its words): its resolves are drawn from now on, and a resolve left out is drawn now.
void DepthResolveReadLocked(HostTexture &dest, int path = 0);  // path: 0 slot, 1 alias, 2 words (the log)

void ResolveStateLocked(const u8 *device_state, u32 flags, const ClearRect *source_rect,
                        u32 dest_texture_va, const d3d::TextureFetchConstant *dest_format,
                        i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                        const float clear_color[4], float clear_depth, u32 clear_stencil);

// blur-nx (2026-11-13, cycle 3: M-35 of Blur's docs/cpu-moonshots-50-1113.md): of the device a resolve reads only
// the words of SetRenderTarget's four targets and SetDepthStencilSurface's surface (kDeviceOffsetRenderTargets, then
// kDeviceOffsetDepthStencil = kDeviceOffsetRenderTargets + 16), the source as word 'flags & 7' (0-7, so eight words:
// what device.U32(kDeviceOffsetRenderTargets + source * 4) read). The queued resolve (backend/queued.cpp) keeps those
// 32 bytes instead of copying the whole 12.9 KB device; ResolveStateLocked reads them out of a whole state and runs the
// same code (exact: nothing else of the device is read).
constexpr u32 kResolveTargetWords = 8;
// blur-nx (2026-11-13, #55 of docs/cpu-near-exact-50-1113.md, exact): a clear reads of the device only the target words
// above and the viewport's four floats (x, y, width, height at kClearViewportOffset: CDevice's, as D3D clamps a clear
// to it). ClearTargetsLocked is the clear on those; ClearStateLocked reads them out of a whole state.
// renut-ultimate (2026-11-14): the offset is the XDK's (d3d.h); blur-nx's 0x3218 is past Katamari's device snapshot.
constexpr u32 kClearViewportOffset = d3d::kDeviceOffsetViewport;
static_assert(kClearViewportOffset + 16 <= d3d::kDeviceSnapshotSize);
// (Port 1887: both in line: a few instructions each.)
[[gnu::always_inline]] inline void ReadClearViewport(const u8 *device_state, float viewport[4]) {  // blur-nx (2026-11-13, #55)
  uint32_t words[4];
  std::memcpy(words, device_state + kClearViewportOffset, sizeof(words));
  for (uint32_t &word : words)
    word = __builtin_bswap32(word);
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09): NFSMW's is a D3DVIEWPORT9 (X, Y, Width, Height as integers; d3d_nfsmw.h).
  for (int i = 0; i < 4; ++i)
    viewport[i] = float(int32_t(words[i]));
#else
  std::memcpy(viewport, words, sizeof(words));
#endif
}
void ClearTargetsLocked(const u32 *target_words, const float *viewport, u32 flags, const ClearRect *rect,
                        const float color[4], float depth, u32 stencil);
static_assert(d3d::kDeviceOffsetDepthStencil == d3d::kDeviceOffsetRenderTargets + 16);
static_assert(d3d::kDeviceOffsetRenderTargets + kResolveTargetWords * 4 <= d3d::kDeviceSnapshotSize);
[[gnu::always_inline]] inline void ReadResolveTargets(const u8 *device_state, u32 targets[kResolveTargetWords]) {
  uint32_t words[kResolveTargetWords];
  std::memcpy(words, device_state + d3d::kDeviceOffsetRenderTargets, sizeof(words));
  for (u32 i = 0; i < kResolveTargetWords; ++i)
    targets[i] = __builtin_bswap32(words[i]);
}
void ResolveTargetsLocked(const u32 *targets, u32 flags, const ClearRect *source_rect,
                          u32 dest_texture_va, const d3d::TextureFetchConstant *dest_format,
                          i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                          const float clear_color[4], float clear_depth, u32 clear_stencil);
// Port 1251 (nfsmw-nx and MPayne3-nx, 2026-12-26; render/readback_owner_rule.h): a small resolve is copied back to guest memory a
// frame or two later, and only while the memory is still its texture's. The claim is taken on the game's thread as it calls
// Resolve (the pages the copy would write, as they are then); 'number' 0: nothing the readbacks take. The render thread
// gives it to the next ResolveTargetsLocked, and {} after it.
struct ReadbackClaim {
  uint64_t number = 0;
  bool referenced = false;  // the destination's reference count was not 0
};
namespace detail {
ReadbackClaim ClaimResolveReadback(u32 texture_va, const d3d::TextureFetchConstant &format, const ClearRect *rect, i32 dest_x,
                                   i32 dest_y, u32 level, u32 slice);
// (Port 1626, second part: the claim itself stays in the queued resolve, which outlives its play-back; null: none.)
inline void SetResolveReadbackClaimLocked(const ReadbackClaim *claim) { g_pass_state.resolve_claim = claim; }
}  // namespace detail

// Reads render target 'source' (0-3) of the device state back for the CPU:
// what a color resolve of its rect (0, 0, width, height) into an X8R8G8B8
// texture would write, untiled, as width x height guest words (bytes
// FF RR GG BB each), row after row; the host texels a guest pixel covers at
// the target's render scale are averaged. 'width' and 'height' come back
// clamped to the target. Submits the open command list and waits for the GPU.
// Port 618 (f3-nx, f3_resolve_lock_readback): a 2D 32-bit colour resolve destination's texels as the guest's pixels
// (0xFFRRGGBB big-endian words, row after row; 'width' and 'height' clamped to it). Submits the open command list and
// waits for the GPU. False when 'texture_va' is no such texture.
bool ReadResolvedTextureLocked(u32 texture_va, u32 &width, u32 &height, std::vector<u32> &words);
// Port 2023 (renut_resolve_lock_by_memory): the same for the last resolve destination whose memory begins at 'base_page': its header's
// address and fetch constant, and the box its resolves wrote. False: none that can be read so, or ('cpu_wrote') the CPU has written its
// memory since.
struct ResolvedMemory {
  bool cpu_wrote = false;
  u32 texture_va = 0, fetch[6] = {}, width = 0, height = 0;
  u32 x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  std::vector<u32> words;
};
bool ReadResolvedMemoryLocked(u32 base_page, ResolvedMemory &out);
bool LastResolvedThereLocked(u32 texture_va);  // the last resolve into the texture's memory went through this header
bool ReadRenderTargetLocked(const u8 *device_state, u32 source, u32 &width, u32 &height,
                            std::vector<u32> &words);

// What Swap scans out for the guest front buffer texture, or an empty image.
PresentImage FrontBufferImageLocked(u32 texture_va);
// Port 169 (from fnxf_xiii; banjo_renut_scaler_crop): the same, scanning out the scaler's source rect (x1 y1 x2 y2,
// guest pixels) when it is a part of the front buffer from its corner.
PresentImage FrontBufferImageLocked(u32 texture_va, const i32 scaler[4]);
// banjo-nx (2026-10-19): the texture at that address holds what a resolve wrote (not a new, uninitialised image).
bool FrontBufferWrittenLocked(u32 texture_va);

// Port 1546 (renut_draw_into_swap_image; see draw.cpp). EarlySwapImageLocked (backend/present.cpp): the display's next image, taken now for
// this frame's present; what is recorded from here on may draw into it. False: not now, nothing taken.
bool EarlySwapImageLocked(uint32_t width, uint32_t height, uint32_t &index);
bool SwapTargetPresentLocked(PresentImage *image, uint32_t index, bool taken, bool plain, bool game);
void SwapImagesGoLocked();

// A vertex declaration record at 'declaration_va' is being destroyed.
void ForgetVertexDeclarationLocked(u32 declaration_va);
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, ZPass: backend/queued.cpp): the block's first pass, depth only. State.mutex.
// nfsmw-nx (2026-12-09, nfsmw_tapados): the view-projection of the resolve about to run (null: none), and the reduced
// depths published once their frame's GPU work is done (render/draw.cpp).
void TapadosFijarVP(const float *vp, int vista = -1);
void TapadosCompletarLocked(uint32_t frame_slot);
// nfsmw-nx (2026-12-09): the game's declaration at 'va' (src/nfsmw_motor/shaders.cpp). State.mutex.
struct VertexDeclarationRecord;
const VertexDeclarationRecord *FindVertexDeclarationLocked(u32 va);
#endif
// banjo-nx (2026-10-23, batch 6b): the 10 s report's repeat census line (banjo_renut_diag_repeat_census), or empty.
std::string RepeatCensusReport();

// banjo-nx (2026-10-26, banjo_renut_diag_unleashed_census): what Unleashed's resource model and record-time
// translation would find in N&B. Resources: the headers our Create hooks made (kind 1 vertex buffer, 2 index buffer,
// 3 texture, 4 a texture header the game had D3D_SetTextureHeader write), and the Lock calls by kind. Runs: each
// RunCommandBuffer's recordings, counted as run before (the same recording again) or not.
RENUT_SWITCH_HOT(UnleashedCensusOn, ::banjo::renut_gpu::kDsUnleashedCensusOn)  // pgr4-nx (2026-12-09, the inlining pass)
void NoteHookResource(u32 header, u8 kind);
void ForgetHookResource(u32 header);
void NoteResourceLock(u32 resource, u32 bytes);
void NoteCommandBufferRun(const void *recording, u32 draws, uint64_t swap);
std::string UnleashedCensusReport();
std::string FastCensusReport();  // banjo-nx (2026-10-26, banjo_renut_diag_fast_census)
// banjo-nx (2026-10-26, the record-time draw path): the fast draws' 10 s line (empty when none), and the executor's
// kept state dropped (a shader or vertex declaration record destroyed).
std::string FastDrawReport();
std::string TextureAnswersReport();  // banjo-nx (2026-10-27): FillTextures' answers by kind
std::string CheckAheadReport();  // pgr4-nx (2026-12-08, A/B 513; render/textures.cpp)
// Port 1562, second part (2026-12-27): the static state every draw reads and writes that is too large for hot_data.txt's blocks
// (above 256 bytes): 'add' with each piece's place and size (backend/cold_start.cpp asks for their lines after a long wait).
void ForDrawOwnData(void (*add)(const void *, size_t));
// banjo-nx (2026-10-27, banjo_renut_diag_draw_kinds): the replay's draws by kind (shadow: a depth target and no pixel
// shader; other draws without one; colour draws), with the render thread's time from the op's state to the draw's end,
// the fields that changed, and the runs of one kind. Replay times each draw op when DrawKindsCensusOn.
RENUT_SWITCH_HOT(DrawKindsCensusOn, ::banjo::renut_gpu::kDsDrawKindsCensusOn)  // pgr4-nx (2026-12-09, the inlining pass)
void NoteDrawKind(uint64_t ticks);
// banjo-nx (2026-10-27): a replayed draw that changed no field and wrote no constant since the draw before, drawing the
// indices right after its range with the same primitive and base vertex ('same_state' without the range test).
void NoteDrawMerge(bool same_state, bool contiguous);
// banjo-nx (2026-10-27, render thread night, banjo_renut_merge_draws / A/B 33): whether the device's shaders let a draw
// take the draws after it that change nothing (MergeDrawsOn): none exports, skins once, draws fur or the composite.
bool MergeDrawsOn();
bool MergeableShadersLocked(const u8 *device_state);
// banjo-nx (2026-10-27, banjo_renut_shadow_sort): whether draws of these shaders (guest addresses; pixel 0: none) may be
// replayed in another order: both known, neither exporting memory, skinning once or of the fur family, no composite.
bool SortableShadersLocked(u32 vs_va, u32 ps_va);
// The same test from a shader's hash and cache entry, on any thread (where a shader object is made).
bool ShaderSortableByHash(uint64_t hash, const ShaderCacheEntry *entry, bool pixel);
void CountMergedDraws(uint64_t draws, uint64_t ops);
std::string DrawKindsReport();
std::string DroppedDrawsReport();  // halo3-nx (2026-11-03): draws that never reached the GPU, by why
// Port 611 (pgr4-nx, renut_acted_census): the "[census] acted since the start" line (empty with the key off).
std::string ActedCensusReport();
inline uint64_t RenderTicks() {
#if defined(__aarch64__)
  uint64_t t;
  asm volatile("mrs %0, cntpct_el0" : "=r"(t));
  return t;
#else
  return uint64_t(__builtin_ia32_rdtsc());
#endif
}
void InvalidateFastDrawLocked(bool keep_pipelines = false);  // port 1103
void ForgetBoundGraphicsStateLocked();  // asura-nx (textures.cpp CopyStackedResolve)
// banjo-nx (2026-10-28, per-draw night): a shader or vertex declaration record about to go (or a vertex shader's bound
// declaration about to be replaced): the fast path's state only when it holds that record, and the stream memo (it names
// records). The pipeline choices (cache entries, built pipelines: KeepShader keeps a record's host shader) stay.
void InvalidateFastDrawForRecordLocked(const void *record);
// Port 1603: right behind a draw, before its chain hint goes: the shader records it found (null: none at that address). False: not
// known (it was drawn by a way that keeps nothing).
bool LastDrawShadersLocked(const ShaderRecord *&vs, const ShaderRecord *&ps);
u32 FastTextureMaskGuess();
void PrefetchTextureMemoLocked(u32 va, const d3d::TextureFetchConstant &fetch);
// banjo-nx (2026-10-26, API-level stage 2): the 10 s "[renut] whole buffers" line; resets its counts.
std::string WholeBuffersReport();
std::string ConvertReuseReport();  // banjo-nx (2026-10-26, banjo_renut_convert_reuse)

// Once per guest Swap: ages the converted vertex stream cache and drops the
// streams no draw has read for a while.
void AdvanceStreamCacheFrameLocked();

// For the memory report: the converted vertex stream and index caches (the
// pool's host memory and what the copies in it take).
struct StreamCacheMemory {
  uint64_t pool_bytes = 0;
  uint64_t cached_bytes = 0;
  size_t streams = 0;
  size_t index_ranges = 0;
};
StreamCacheMemory StreamCacheMemoryLocked();

} // namespace renut::gpu
