/**
 * @file    gpu/d3d/d3d_native.h
 * @brief   N&B's D3D runtime as native code: the device-state work of its D3D
 *          calls, ported from the game's own code (default.xex), without a GPU.
 *
 * Every D3D call the renderer hooks is implemented natively from N&B's
 * disassembly, here or in the hooks (gpu/d3d/hooks). The ports keep the device's
 * shadow state exactly as N&B's D3D does: the constants, the register images
 * (m_*Packet), the bound objects, the dirty masks (m_Pending) and the fences.
 * The renderer reads that state at every draw. What they leave out is what
 * only the GPU needed: command packets, ring and segment bookkeeping, cache
 * flushes, the GPU-side copies of command buffer resource lists.
 *
 * The command ring is a stub, as in reblue: m_pRing points at a scratch block
 * that KickOff rewinds. N&B code that writes packets inline (D3D's header
 * helpers compiled into the game) writes there, and nothing reads it.
 *
 * Offsets are byte offsets into the device allocation, as N&B's code uses them
 * (d3d.h names the ones the renderer reads).
 */
#pragma once

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>  // ssasr-nx (the thread batch F1): LogSetterWrite
#include <limits>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"

namespace renut::gpu::native {

// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-10-19): the device's dirty masks after a capture. The base's native D3D
// consumes them as the original draws do; NFSMW's own D3D carries them, and its layer's FlushState leaves them as the
// original does, which keeps some on purpose (BeginVertices takes the streams bit 0x400 off and sets it again for the
// next draw). Clearing them here would lose those: NFSMW's are left as they are (the renderer never reads them from
// the snapshot).
inline void ClearDeviceMasks(d3d::Device *device) {
#if defined(NFSMW_MOTOR_BASE)
  (void)device;
#else
  for (auto &mask : device->m_Pending)
    mask = 0;
#endif
}

// banjo-nx (2026-10-26, banjo_renut_tags): the device chunks the native layer writes, per recording device. A recorded
// op keeps the device's chunks that changed since the device's previous op (command_buffers.cpp NewOp, its "plain"
// chunks: the fetch constants' twelve of 64 bytes, 0x480-0x77F, bits 0-11, then the tail's from the bool constants,
// 0x2780, to the snapshot's end, bits 12-52), found by comparing every chunk with a shadow: a quarter of each
// recording thread. The setters below mark the chunk of each byte they write in their device's slot, and NewOp
// compares only those. A device without a slot of its own (the title devices, which two threads may use at once, and
// any past kTouchSlots) marks a sink slot nobody reads, and is compared whole. Writes outside the setters mark their chunks with Touch*; a write nothing
// marks (the game's own code writing a device field) is what banjo_renut_tags_check finds.
constexpr u32 kTouchFetchBegin = 0x480, kTouchFetchEnd = 0x780, kTouchTailBegin = 0x2780;
constexpr u32 kTouchLines = (d3d::kDeviceSnapshotSize + 63) / 64;
static_assert(kTouchFetchBegin % 64 == 0 && kTouchFetchEnd % 64 == 0 && kTouchTailBegin % 64 == 0);
struct TouchTable {
  uint64_t bit[kTouchLines];
};
constexpr TouchTable MakeTouchTable() {
  TouchTable t{};
  for (u32 line = 0; line < kTouchLines; ++line) {
    const u32 at = line * 64;
    if (at >= kTouchFetchBegin && at < kTouchFetchEnd)
      t.bit[line] = uint64_t(1) << ((at - kTouchFetchBegin) / 64);
    else if (at >= kTouchTailBegin)
      t.bit[line] = uint64_t(1) << ((kTouchFetchEnd - kTouchFetchBegin) / 64 + (at - kTouchTailBegin) / 64);
  }
  return t;
}
inline constexpr TouchTable kTouchTable = MakeTouchTable();
static_assert((kTouchFetchEnd - kTouchFetchBegin) / 64 + (kTouchLines * 64 - kTouchTailBegin) / 64 <= 64);
// The chunk bit of device byte 'offset'; 0 outside the chunks.
constexpr uint64_t TouchBit(u32 offset) {
  return offset < kTouchLines * 64 ? kTouchTable.bit[offset >> 6] : 0;
}
constexpr uint64_t TouchBits(u32 offset, u32 size) {
  uint64_t bits = 0;
  for (u32 line = offset >> 6; size && line < kTouchLines && line * 64 < offset + size; ++line)
    bits |= kTouchTable.bit[line];
  return bits;
}

// banjo-nx (2026-10-26, banjo_renut_tags, after the first emulator check): the game's own code writes some device
// fields itself (Direct3D's inline setters compiled into it: a ZEnable as the depth control word and the private copy
// at 0x2E64, a sampler's address mode in its fetch constant, the vertex declaration), which no setter of ours marks.
// Such a write sets the field's dirty tag too (m_Pending words 2-4, D3DTAGCOLLECTION), or the GPU would never get the
// new state: the tags pending at an op (and those cleared before it, TouchTags) count as marks. A fetch constant's tag
// (word 3, bit 31 - n) is its chunks, its texture word and the stream words; any other tag the render state's chunks: the
// bool and integer constants and the register packets (0x2780-0x2A7F) and the private render state (0x2E00-0x2EFF; on
// title update 3 0x2E04-0x2F07, its CDevice 4 bytes longer from 0x2AC0 and 8 from 0x2E30).
constexpr uint64_t kStateTagChunks = TouchBits(0x2780, 0x300) | TouchBits(0x2DF4, 0x108);  // katamari-nx: 0x2E00->0x2DF4
struct FetchTagTable {
  uint64_t chunks[32];
};
constexpr FetchTagTable MakeFetchTagTable() {
  FetchTagTable t{};
  for (u32 n = 0; n < 32; ++n) {
    t.chunks[n] = TouchBits(kTouchFetchBegin + n * 24, 24);
    // The texture word of a texture fetch constant (0x3108 + 4n on title update 3; 0x3100 on the base), and the stream
    // words and strides (0x30B4-0x3107; 0x30AC-0x30FF):
    // any fetch constant may hold vertex fetches (SetVertexFetchConstant's slot (0x5F - register) / 3).
    if (n < d3d::kTextureFetchSlots)
      t.chunks[n] |= TouchBits(d3d::kDeviceOffsetTextures + n * 4, 4);
    t.chunks[n] |= TouchBits(d3d::kDeviceOffsetStreamSources, d3d::kDeviceOffsetTextures - d3d::kDeviceOffsetStreamSources);
  }
  return t;
}
inline constexpr FetchTagTable kFetchTagChunks = MakeFetchTagTable();
static_assert(kTouchFetchBegin + 32 * 24 == kTouchFetchEnd);
// ssasr-nx (2026-11-27, batch 5's N18 after the thread batch, 941eac99; ssasr_tags_narrow, off): a state tag (m_Pending
// word 2, bit n) stands for all 17 render-state chunks above. In ssasr-nx 91-98 % of the tagged draws carried tags 2.10
// and 2.17 alone, and the game's own code (Direct3D's inline setters compiled into it) sets them only beside stores to a
// few fields: those tags can stand for the chunks of those fields alone (22 chunks a draw compared and copied there,
// 13.6 narrowed). Which tags, and which fields, are the game's (its code and its XDK's device layout), so the base has
// no map of its own: a port names it in ssasr_tags_narrow_map (banjo_renut_tuning.cpp, ParseTagsNarrowMap) after its
// census (ssasr_renut_host50_census's "N18 census"; every store that sets the tag, found in the game's code). A set may
// name chunks outside kStateTagChunks (an extra chunk is one more compare). The D3D library's own processors that set tags from
// run-time masks (ssasr-nx: sub_8212DAA8, sub_82134E60) get a mid-asm hook at their entry in the port's
// title_midasm_hooks that calls MarkStateTagsWide(r3) below. A change the narrowed tags miss is the mark check's
// (banjo_renut_tags_check, the staged deltas' sparse compare): NoteUnmarked turns this off for the run.
// Off, or no map: every state tag stands for all 17, as before.
inline bool g_tags_narrow = false;
inline uint64_t g_narrow_tags = 0;         // the state tags (word 2's bits) that have a narrowed set
inline uint64_t g_narrow_chunks[64] = {};  // per tag: its chunks
// renut-ultimate (2026-12-18, A/B 728): 'narrow_off' says g_tags_narrow was found off (it is never turned on again
// once off), so it is not read: the same answer.
inline uint64_t TagChunks(uint64_t states, uint64_t fetch, uint64_t misc, bool narrow_off = false) {
  uint64_t chunks;
  if (!narrow_off && g_tags_narrow && (states & ~g_narrow_tags) == 0 && (misc | (fetch >> 32)) == 0) {
    chunks = 0;
    for (uint64_t bits = states; bits; bits &= bits - 1)
      chunks |= g_narrow_chunks[std::countr_zero(bits)];
  } else {
    chunks = (states | misc | (fetch >> 32)) ? kStateTagChunks : 0;
  }
  for (uint32_t bits = uint32_t(fetch); bits; bits &= bits - 1)
    chunks |= kFetchTagChunks.chunks[31 - std::countr_zero(bits)];
  return chunks;
}

// banjo-nx (2026-10-26, setter rewrite, banjo_renut_touch_compare): the setters store a word, half or byte and mark its
// chunk only when the value differs from the device's (Unleashed's compare-on-set): the game sets most of a draw's state
// again unchanged (22 chunks marked an op, 4.9 changed), and every marked chunk is compared and copied by NewOp. Exact:
// an unchanged value leaves the device as it was, and a value changed earlier since the op was marked then. A/B 26.
inline bool g_touch_compare = true;
// banjo-nx (2026-10-26, setter rewrite, banjo_renut_tags_apart): a recording device's setters (a device with a slot of
// its own) keep their dirty tags (m_Pending words 2-4) out of the device: their writes mark their own chunks already, and
// a tag in the device made NewOp compare every chunk the tag may stand for (the 16 render state chunks for any state
// tag) as if the game had written them inline. The device's tags are then the inline writes' alone. Nothing reads a
// recording device's tags but NewOp (the ops keep chunks, not tags); Begin/End/ResetAllState still set and clear them
// whole. Turned off (back to the setters' tags in the device) by the first change a check finds unmarked. A/B 27.
inline bool g_tags_apart = true;

// One slot a cache line (recording threads mark their devices' at once): the devices' 1 to kTouchSlots - 1, then the
// sinks (by the device's address, so two devices' marks meet on one line only by chance).
constexpr u32 kTouchSlots = 16, kTouchSinks = 16;
struct alignas(64) TouchSlot {
  uint64_t chunks = 0;
};
inline TouchSlot g_touch[kTouchSlots + kTouchSinks];
// The devices of slots 1 to kTouchSlots - 1 (0: free).
inline std::atomic<u32> g_touch_va[kTouchSlots] = {};
// Device address -> slot, direct-mapped by a hash of the address (va << 32 | slot; 0 empty), so every hook finds its
// device's slot with one load and no call (a thread_local is a call on the Switch: __aarch64_read_tp). A device takes
// its slot here when it gets one (TrackDeviceTouches, at its creation: before any thread uses it); an entry another
// device's took is found again by TouchSlotSlow.
constexpr u32 kTouchMapBits = 6;
inline std::atomic<uint64_t> g_touch_map[1u << kTouchMapBits] = {};
constexpr u32 TouchMapIndex(u32 va) {
  return (va * 0x9E3779B1u) >> (32 - kTouchMapBits);
}
[[gnu::noinline, gnu::cold]] u32 TouchSlotSlow(u32 va);  // d3d_native_state.cpp
[[gnu::always_inline]] inline u32 TouchSlotOf(u32 va) {
  const uint64_t e = g_touch_map[TouchMapIndex(va)].load(std::memory_order_relaxed);
  if (u32(e >> 32) == va && e)
    return u32(e);
  return TouchSlotSlow(va);
}
// A recording device (CreateDevice, no hardware): gives it a slot, all of its chunks marked. Again for a device made
// again at the same address.
void TrackDeviceTouches(u32 va);  // d3d_native_state.cpp
// The chunks marked since the last take, which clears them; false for a device without a slot.
inline bool TakeTouches(u32 va, uint64_t *chunks) {
  const u32 slot = TouchSlotOf(va);
  if (slot - 1 >= kTouchSlots - 1)
    return false;
  *chunks = g_touch[slot].chunks;
  g_touch[slot].chunks = 0;
  return true;
}

// ssasr-nx (2026-11-27, batch 5; out/batch5_plan.md), set by the delta chain (backend/queued.cpp) for the drawing
// device's touch slot (a sink) while its marked deltas run:
//  H2/H3: the setters of that slot keep their dirty tags (m_Pending words 2-4) out of the device, as a recording
//    device's do (g_tags_apart): every byte they write is marked already, and a tag made the capture compare all the
//    chunks it may stand for (the 17 render-state chunks for any state tag). The tags in the device are then the
//    game's own inline writes' alone. Nothing else reads the drawing device's tags (ClearPending and the capture
//    clear them at every draw).
//  H31: a new mark asks for the chain's shadow line of the same offset, so the capture's compare finds both lines
//    in the cache (its hottest samples were waits on those loads).
inline u32 g_chain_tags_apart_slot = ~0u;
inline u32 g_chain_prefetch_slot = ~0u;
inline const u8 *g_chain_shadow = nullptr;

// ssasr-nx (2026-11-27, the thread batch F1, ssasr_setter_log): the drawing device's setter writes since its last draw,
// for the submit worker (backend/queued.cpp): a chunk only the setters wrote (SetW / SetH / SetB / SetQ, each logged
// with the bytes it left in the device) is rebuilt from the worker's shadow and these entries instead of read from the
// device at the draw. Any other mark of a chunk (a plain Touch after a write of its own, TouchRange, TouchAll,
// TouchTags) puts it in g_log_raw: copied from the device as before. g_log_slot: the drawing device's slot while it is
// on (queued.cpp PlaceDeltaShadow), else ~0u: nothing logged, one compare a write.
struct SetterLogEntry {
  u16 offset = 0;
  u8 size = 0;
  u8 pad = 0;
  u32 pad2 = 0;
  u64 bytes = 0;  // the bytes written, in guest order (the device's)
};
constexpr u32 kSetterLogEntries = 256;
struct SetterLog {
  u32 count = 0;
  bool overflow = false;  // more than kSetterLogEntries since the draw: every touched chunk is copied raw
  SetterLogEntry entry[kSetterLogEntries];
};
inline u32 g_log_slot = ~0u;
inline uint64_t g_log_raw = 0;

// pgr4-nx (2026-12-11, the main game thread's host code; renut_setter_hot_line, A/B 610): every setter write read
// g_touch_compare (compare-on-set), and each one that changed the device g_chain_prefetch_slot, g_chain_shadow and
// g_log_slot, each Dirty g_tags_apart and g_chain_tags_apart_slot, and each render and sampler state hook
// ssasr_host50's latch and item (#11, #10): five lines besides the device's, most of them out of the A57's two-way L1
// by the next setter (the game's code between). e153's main thread had ~1.5 % on those loads themselves; DrawHot (A/B
// 606) took 1.8 % from the draw's own such reads. Now one line: copies of those globals (SyncSetterHot after every
// write of them: the same values at every read) and the hooks' two items (RefreshSetterHot, at the Swap). A reader
// takes the line's copy or the global (SetterField: the address chosen, then one load), as A/B 610's half says.
struct alignas(64) SetterHot {
  bool on = false;              // renut_setter_hot_line, less A/B 610's off half (RefreshSetterHot)
  bool fixed_states = false;    // ssasr_renut_host50 #11 (SetRenderStateHook)
  bool fixed_samplers = false;  // ssasr_renut_host50 #10 (SetSamplerStateHook)
  bool touch_compare = true;    // the copies (SyncSetterHot)
  bool tags_apart = true;
  u32 chain_tags_apart_slot = ~0u;
  u32 chain_prefetch_slot = ~0u;
  u32 log_slot = ~0u;
  const u8 *chain_shadow = nullptr;
  // pgr4-nx (2026-12-11, A/B 612; DeviceAt): the drawing device (the delta chain's, PlaceDeltaShadow) with its touch
  // slot and bytes, so a hook's Device needs neither the touch map's line nor the guest base's. 0: none (cleared when a
  // device is made at its address, TrackDeviceTouches). dev_on: renut_setter_device_cached, less A/B 612's off half.
  bool dev_on = false;
  // renut-ultimate (2026-12-18, Katamari's draw thread): set once a frame (queued.cpp's RefreshDrawHot); the struct
  // stays one line (64 bytes).
  uint8_t round3 = 0;           // renut-ultimate (2026-12-18): the third round's setter switches (kRound3*), once a frame
  u32 dev_va = 0, dev_slot = 0;
  uint8_t round4 = 0;           // renut-ultimate (2026-12-18): the fourth round's kept setter switch (kRound4ListLines)
  u8 *dev_bytes = nullptr;
};
static_assert(sizeof(SetterHot) == 64, "the setter line stays one line");
inline SetterHot g_setter_hot;
// renut-ultimate (2026-12-18, renut_host_round3): SetterHot::round3's bits, each its in-run A/B.
constexpr uint8_t kRound3Blend = 1, kRound3SsFilter = 2, kRound3Viewport = 4, kRound3Scissor = 8, kRound3SurfaceInfo = 16,
                  kRound3Predication = 32, kRound3StreamWords = 64;  // A/B 735, 736, 740, 741, 742, 743, 744
// renut-ultimate (2026-12-18, renut_host_round4): SetterHot::round4's bits, each its in-run A/B.
constexpr uint8_t kRound4ListLines = 16;  // A/B 758
// A setter's grouped write (Device::SetWordsCompared) may stand for its SetW calls: compare-on-set on, and the device
// not the setter log's (SetWordsCompared logs nothing); as SetTexture's batch (A/B 607) asks.
[[gnu::always_inline]] inline bool GroupedWritesOk(const struct Device &d, uint8_t bit);
inline void SyncSetterHot() {
  SetterHot &h = g_setter_hot;
  h.touch_compare = g_touch_compare;
  h.tags_apart = g_tags_apart;
  h.chain_tags_apart_slot = g_chain_tags_apart_slot;
  h.chain_prefetch_slot = g_chain_prefetch_slot;
  h.log_slot = g_log_slot;
  h.chain_shadow = g_chain_shadow;
}
void RefreshSetterHot();  // d3d_native_state.cpp: at the Swap
// The line's copy (A/B 610's on half) or the global: the address chosen, then one load (the empty asm keeps the
// compiler from loading both and choosing a value).
template <class T>
[[gnu::always_inline]] inline T SetterField(const T &hot, const T &global) {
  const T *p = g_setter_hot.on ? &hot : &global;
  asm("" : "+r"(p));
  return *p;
}
// ssasr-nx (941eac99, N18; ssasr_tags_narrow): for a port's mid-asm hook at the entry of a D3D library function that
// sets state tags from run-time masks (r3 the device): the device's 17 render-state chunks marked, so a narrowed tag
// never has to stand for that function's writes. Nothing while narrowing is off.
inline void MarkStateTagsWide(u32 device_va) {
  if (!g_tags_narrow) return;
  const u32 slot = TouchSlotOf(device_va);
  g_touch[slot].chunks |= kStateTagChunks;
  if (slot == g_log_slot) g_log_raw |= kStateTagChunks;  // (the setter log's device: copied raw)
}
inline SetterLog g_setter_log;
[[gnu::always_inline]] inline void LogSetterWrite(u32 offset, u32 size, const void *guest_bytes) {
  SetterLog &l = g_setter_log;
  if (l.count < kSetterLogEntries) [[likely]] {
    SetterLogEntry &e = l.entry[l.count++];
    e.offset = u16(offset);
    e.size = u8(size);
    u64 b = 0;
    std::memcpy(&b, guest_bytes, size);
    e.bytes = b;
  } else {
    l.overflow = true;
  }
}

// A guest D3D device's bytes, big-endian guest memory. banjo-nx (2026-10-26): 'slot' fills what was padding, so the
// struct stays 16 bytes (two registers in an AArch64 call; a 24-byte one would go through memory).
// ssasr-nx (2026-11-26, batch 4 #42): the members always inline (every setter is made of them).
struct Device {
  u32 va = 0;
  u32 slot = 0;  // banjo-nx (2026-10-26, banjo_renut_tags): its g_touch slot
  u8 *bytes = nullptr;

  explicit operator bool() const { return bytes != nullptr; }

  // banjo-nx (2026-10-26, banjo_renut_tags): marks the chunks written. For a constant offset the bit is a constant (and
  // nothing for an offset outside the chunks). No test: a device without a slot marks its thread's sink.
  [[gnu::always_inline]] void Touch(u32 offset) const {
    g_touch[slot].chunks |= TouchBit(offset);
    if (slot == SetterField(g_setter_hot.chain_prefetch_slot, g_chain_prefetch_slot))  // ssasr-nx (2026-11-27, batch 5 H31)
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (offset & ~63u));
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]  // ssasr-nx (the thread batch F1): a write not logged: copied raw
      g_log_raw |= TouchBit(offset);
  }
  // ssasr-nx (2026-11-27, the thread batch F1): a setter's write, logged (the Set* below).
  [[gnu::always_inline]] void TouchLogged(u32 offset, u32 size) const {
    const uint64_t bits = TouchBit(offset) | TouchBit(offset + size - 1);
    g_touch[slot].chunks |= bits;
    if (slot == SetterField(g_setter_hot.chain_prefetch_slot, g_chain_prefetch_slot))  // ssasr-nx (2026-11-27, batch 5 H31)
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (offset & ~63u));
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot) && bits) [[unlikely]]  // (outside the chunks, e.g. m_Pending: nothing the capture reads)
      LogSetterWrite(offset, size, bytes + offset);
  }
  [[gnu::always_inline]] void TouchRange(u32 offset, u32 size) const {
    g_touch[slot].chunks |= TouchBits(offset, size);
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]  // (F1)
      g_log_raw |= TouchBits(offset, size);
  }
  [[gnu::always_inline]] void TouchAll() const {
    g_touch[slot].chunks = ~uint64_t(0);
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]  // (F1)
      g_log_raw = ~uint64_t(0);
  }
  // banjo-nx (2026-10-26): before m_Pending words 2-4 are cleared other than by an op (TagChunks).
  [[gnu::always_inline]] void TouchTags() const {
    const uint64_t bits = TagChunks(Q(2 * 8), Q(3 * 8), Q(4 * 8));
    g_touch[slot].chunks |= bits;
    if (slot == SetterField(g_setter_hot.log_slot, g_log_slot)) [[unlikely]]  // (F1)
      g_log_raw |= bits;
  }

  [[gnu::always_inline]] u32 W(u32 offset) const { return *reinterpret_cast<const be_u32 *>(bytes + offset); }
  [[gnu::always_inline]] void SetW(u32 offset, u32 value) {
    be_u32 &word = *reinterpret_cast<be_u32 *>(bytes + offset);
    if (u32(word) == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))  // banjo-nx (2026-10-26): compare-on-set
      return;
    word = value;
    TouchLogged(offset, 4);  // ssasr-nx (the thread batch F1): Touch, and the write logged
  }
  // pgr4-nx (2026-12-11, A/B 607): N contiguous words set as a group: each compared, only the changed ones written,
  // and the lines they are in marked once (the chain shadow's asked for as TouchLogged does). The caller has checked
  // compare-on-set (g_touch_compare) and that the device is not the setter log's (g_log_slot): no log entries here.
  // The lines from the first changed word to the last: for words within two lines, exactly those holding a change.
  template <u32 N>
  [[gnu::always_inline]] void SetWordsCompared(u32 offset, const u32 (&value)[N]) {
    static_assert(N >= 1 && N <= 16);  // (at most 64 bytes: two lines at most)
    be_u32 *const word = reinterpret_cast<be_u32 *>(bytes + offset);
    u32 changed = 0;
    for (u32 k = 0; k < N; ++k) {
      if (u32(word[k]) != value[k]) {
        word[k] = value[k];
        changed |= 1u << k;
      }
    }
    if (!changed)
      return;
    const u32 first = offset + 4 * u32(std::countr_zero(changed));
    const u32 last = offset + 4 * u32(31 - std::countl_zero(changed)) + 3;
    g_touch[slot].chunks |= TouchBit(first) | TouchBit(last);
    if (slot == SetterField(g_setter_hot.chain_prefetch_slot, g_chain_prefetch_slot)) {  // (H31, as TouchLogged)
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (first & ~63u));
      __builtin_prefetch(SetterField(g_setter_hot.chain_shadow, g_chain_shadow) + (last & ~63u));
    }
  }
  [[gnu::always_inline]] u16 H(u32 offset) const { return *reinterpret_cast<const be_u16 *>(bytes + offset); }
  [[gnu::always_inline]] void SetH(u32 offset, u16 value) {
    be_u16 &half = *reinterpret_cast<be_u16 *>(bytes + offset);
    if (u16(half) == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    half = value;
    TouchLogged(offset, 2);
  }
  [[gnu::always_inline]] u8 B(u32 offset) const { return bytes[offset]; }
  [[gnu::always_inline]] void SetB(u32 offset, u8 value) {
    if (bytes[offset] == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    bytes[offset] = value;
    TouchLogged(offset, 1);
  }
  [[gnu::always_inline]] float F(u32 offset) const { return std::bit_cast<float>(W(offset)); }
  [[gnu::always_inline]] void SetF(u32 offset, float value) { SetW(offset, std::bit_cast<u32>(value)); }
  [[gnu::always_inline]] u64 Q(u32 offset) const { return *reinterpret_cast<const be_u64 *>(bytes + offset); }
  [[gnu::always_inline]] void SetQ(u32 offset, u64 value) {
    be_u64 &quad = *reinterpret_cast<be_u64 *>(bytes + offset);
    if (u64(quad) == value && SetterField(g_setter_hot.touch_compare, g_touch_compare))
      return;
    quad = value;
    TouchLogged(offset, 8);  // (both chunks: a 4-aligned offset may end in the next chunk)
  }

  // m_Pending[word] (D3DTAGCOLLECTION).
  [[gnu::always_inline]] u64 Pending(u32 word) const { return Q(word * 8); }
  [[gnu::always_inline]] void SetPending(u32 word, u64 value) { SetQ(word * 8, value); }
  [[gnu::always_inline]] void Dirty(u32 word, u64 bits) {
    // banjo-nx (2026-10-26): banjo_renut_tags_apart; ssasr-nx (2026-11-27, batch 5 H2/H3): the drawing device's too
    if (word >= 2 && SetterField(g_setter_hot.tags_apart, g_tags_apart) &&
        (slot - 1 < kTouchSlots - 1 || slot == SetterField(g_setter_hot.chain_tags_apart_slot, g_chain_tags_apart_slot)))
      return;
    SetPending(word, Pending(word) | bits);
  }
};
static_assert(sizeof(Device) == 16);
[[gnu::always_inline]] inline bool GroupedWritesOk(const Device &d, uint8_t bit) {
  return (g_setter_hot.round3 & bit) && SetterField(g_setter_hot.touch_compare, g_touch_compare) &&
         d.slot != SetterField(g_setter_hot.log_slot, g_log_slot);
}

// ssasr-nx (2026-11-26, batch 4 #7): always inline (a call of its own at every setter in the console's profile, 0.15 ms
// a frame); TouchSlotSlow, the first lookup of a device, stays out of line.
[[gnu::always_inline]] inline Device DeviceAt(u32 va) {
  const SetterHot &h = g_setter_hot;  // pgr4-nx (2026-12-11, A/B 612): the drawing device from the setter line
  if (h.dev_on && va == h.dev_va && va) [[likely]]
    return Device{va, h.dev_slot, h.dev_bytes};
  return Device{va, TouchSlotOf(va), GuestPtr<u8>(va)};
}

// The PowerPC field operations N&B's code uses, with bits counted from the
// least significant: insrwi (Insert) and extrwi (Extract).
constexpr u32 FieldMask(u32 shift, u32 width) {
  return (width >= 32 ? ~0u : ((1u << width) - 1)) << shift;
}
constexpr u32 Insert(u32 word, u32 value, u32 shift, u32 width) {
  const u32 mask = FieldMask(shift, width);
  return (word & ~mask) | ((value << shift) & mask);
}
constexpr u32 Extract(u32 word, u32 shift, u32 width) {
  return (word >> shift) & FieldMask(0, width);
}

// D3D's GPU address for a CPU address (the expression its code inlines).
constexpr u32 GpuAddress(u32 cpu_address) {
  return (cpu_address & 0x1FFFFFFFu) + (((cpu_address >> 20) + 0x200u) & 0x1000u);
}

// fctiwz / fctidz: truncate, saturating, NaN to the most negative value.
inline i32 TruncateToI32(double value) {
  if (std::isnan(value))
    return std::numeric_limits<i32>::min();
  if (value >= 2147483647.0)
    return std::numeric_limits<i32>::max();
  if (value <= -2147483648.0)
    return std::numeric_limits<i32>::min();
  return static_cast<i32>(value);
}
inline i64 TruncateToI64(double value) {
  if (std::isnan(value))
    return std::numeric_limits<i64>::min();
  if (value >= 9223372036854775807.0)
    return std::numeric_limits<i64>::max();
  if (value <= -9223372036854775808.0)
    return std::numeric_limits<i64>::min();
  return static_cast<i64>(value);
}

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, docs/motor-base-plan.md): Need for Speed: Most Wanted's device (XDK 2.0.2135, d3d_nfsmw.h).
// Its own D3D runs (the hooks in d3d/hooks are not built in this build): only the fields the draw, queue and command
// buffer paths read are here, at NFSMW's offsets (docs/estudios/censo_d3d_nfsmw.md in app/nfsmw_render). A field the
// native runtime alone used has no NFSMW counterpart here, so a new reader fails to build rather than read a Katamari
// offset.
namespace off {
constexpr u32 Ring = 0x0;                  // m_pRing
constexpr u32 SetRenderStateCall = 96;     // [97]
constexpr u32 SetSamplerStateCall = 484;   // [20]
constexpr u32 GetRenderStateCall = 564;    // [97]
constexpr u32 GetSamplerStateCall = 952;   // [20]
constexpr u32 TextureFetch = 0x480;        // m_Constants.TextureFetch[26], 24 bytes each
constexpr u32 VertexFetch = 0x6F0;         // m_Constants.VertexFetch[18], 8 bytes each
constexpr u32 SurfaceInfo = 0x2CC0;        // m_DestinationPacket (Katamari's + 0x440)
constexpr u32 Color0Info = 0x2CC4;
constexpr u32 DepthInfo = 0x2CC8;
constexpr u32 WindowOffset = 0x2D00;       // m_WindowPacket
constexpr u32 WindowScissorTL = 0x2D04;
constexpr u32 WindowScissorBR = 0x2D08;
constexpr u32 ColorMask = 0x2D1C;          // m_ValuesPacket
constexpr u32 DepthControl = 0x2D74;       // m_ControlPacket
constexpr u32 BlendControl0 = 0x2D78;
constexpr u32 ColorControl = 0x2D7C;
constexpr u32 HiControl = 0x2D80;
constexpr u32 ClipControl = 0x2D84;
constexpr u32 ModeControl = 0x2D88;
constexpr u32 BlendControl1 = 0x2D98;
constexpr u32 BlendControl2 = 0x2D9C;
constexpr u32 BlendControl3 = 0x2DA0;
constexpr u32 FenceCompletion = 10384;     // -> the completed-fence word
constexpr u32 FenceTag = 10396;            // the current fence
// The blocks byte (0x28C0): 0x01/0x20 ZPass, 0x02 ZPass pending, 0x04 extensions / predicate, 0x08 825AB9A0's block,
// 0x10 tiling (BeginTiling 825992F0). Katamari's Flags at 0x2ABC has tiling at 0x20.
constexpr u32 Flags = 10432;
constexpr u32 ScissorRect = 12832;         // SetScissorRect's RECT
constexpr u32 IndexBuffer = 12532;
constexpr u32 RenderTargets = 12536;       // [4]
constexpr u32 DepthStencil = 12552;
constexpr u32 StreamSources = 12556;       // [16] {offset, VB}: 8 bytes a stream (Katamari: the VB alone)
constexpr u32 StreamStrides = 12688;       // u8[16], stride / 4
constexpr u32 Textures = 12704;            // [26]
constexpr u32 Predication = 12960;         // tile predication of the next draws, 0 none (Katamari: ~0 none)
constexpr u32 TilingSurfaces = 12972;      // the 4 targets and depth BeginTiling bound
constexpr u32 TileCount = 12992;
constexpr u32 TileRects = 12996;           // D3DRECT[TileCount]
// SetPredication (825991C0) and SetCommandBufferPredication (825992E8) write +12960 alone: no tile and run words of
// their own as Katamari's 0x2AB4/0x2AB8. Only the tessellated twin draws' comparisons skip these two (NFSMW does not
// tessellate: censo 1.2), so they name the two words before the predicate, which those comparisons then leave out:
// +12952 (not mapped) and +12956 (the ZFunc BeginZPass saves).
constexpr u32 TilePredication = 12952;
constexpr u32 RunPredication = 12956;
}  // namespace off

static_assert(off::Ring == offsetof(d3d::Device, m_pRing));
static_assert(off::FenceTag == d3d::kDeviceOffsetFenceTag);
static_assert(off::FenceCompletion == d3d::kDeviceOffsetFenceCompletion);
static_assert(off::Flags == d3d::kDeviceOffsetBlocks);
static_assert(off::IndexBuffer == d3d::kDeviceOffsetIndexBuffer);
static_assert(off::RenderTargets == d3d::kDeviceOffsetRenderTargets);
static_assert(off::DepthStencil == d3d::kDeviceOffsetDepthStencil);
static_assert(off::StreamSources == d3d::kDeviceOffsetStreamSources);
static_assert(off::StreamStrides == d3d::kDeviceOffsetStreamStrides);
static_assert(off::Textures == d3d::kDeviceOffsetTextures);
static_assert(off::Predication == d3d::kDeviceOffsetPredication);
static_assert(off::ScissorRect == d3d::kDeviceOffsetScissorRect);
static_assert(off::TilingSurfaces == d3d::kDeviceOffsetTilingSurfaces && off::TileCount == d3d::kDeviceOffsetTileCount &&
              off::TileRects == d3d::kDeviceOffsetTileRects);
static_assert(off::SurfaceInfo == offsetof(d3d::Device, m_DestinationPacket) &&
              off::WindowOffset == offsetof(d3d::Device, m_WindowPacket) &&
              off::ColorMask == offsetof(d3d::Device, m_ValuesPacket) + 0x10 &&
              off::DepthControl == offsetof(d3d::Device, m_ControlPacket) &&
              off::BlendControl3 == offsetof(d3d::Device, m_ControlPacket) + 0x2C);
static_assert(off::TilePredication < off::RunPredication && off::RunPredication + 4 == off::Predication);
// The tiling bit of Flags.
constexpr u8 kFlagsTiling = 0x10;
#else
// Device fields used by more than one part of the runtime.
namespace off {
constexpr u32 Ring = 0x30;                 // m_pRing
constexpr u32 RingLimit = 0x34;            // m_pRingLimit
constexpr u32 RingGuarantee = 0x38;        // m_pRingGuarantee
constexpr u32 PredicatedPending2 = 0x28;   // m_Predicated_PendingMask2
constexpr u32 SetRenderStateCall = 0x40;   // [101]
constexpr u32 SetSamplerStateCall = 0x1D4; // [20]
constexpr u32 GetRenderStateCall = 0x224;  // [101]
constexpr u32 GetSamplerStateCall = 0x3B8; // [20]
constexpr u32 TextureFetch = 0x480;        // m_Constants.TextureFetch[26], 24 bytes each
constexpr u32 VertexFetch = 0x6F0;         // m_Constants.VertexFetch[18], 8 bytes each
constexpr u32 SurfaceInfo = 0x2880;        // m_DestinationPacket
constexpr u32 Color0Info = 0x2884;
constexpr u32 DepthInfo = 0x2888;
constexpr u32 WindowOffset = 0x28C0;       // m_WindowPacket
constexpr u32 WindowScissorTL = 0x28C4;
constexpr u32 WindowScissorBR = 0x28C8;
constexpr u32 ColorMask = 0x28DC;          // m_ValuesPacket
constexpr u32 DepthControl = 0x2934;       // m_ControlPacket
constexpr u32 BlendControl0 = 0x2938;
constexpr u32 ColorControl = 0x293C;
constexpr u32 HiControl = 0x2940;
constexpr u32 ClipControl = 0x2944;
constexpr u32 ModeControl = 0x2948;
constexpr u32 BlendControl1 = 0x2958;
constexpr u32 BlendControl2 = 0x295C;
constexpr u32 BlendControl3 = 0x2960;
constexpr u32 FenceCompletion = 0x2A90;    // -> the completed-fence word
constexpr u32 FenceTag = 0x2A9C;           // the current fence
// Port 435 (2026-11-30; Theft4-NX's R2: its port had to find these two in SetFence by hand). SetFence's immediate
// fences: the completion is written only while FenceNoWrite is 0, its second word is FenceRingBits' low 2 bits | m_pRing.
constexpr u32 FenceNoWrite = 0x5404;       // katamari-nx: 0x541C->0x5404
constexpr u32 FenceRingBits = 0x3A30;      // katamari-nx: 0x3A48->0x3A30
static_assert(FenceNoWrite % 4 == 0 && FenceRingBits % 4 == 0, "SetFence reads them as words");
constexpr u32 CommandBufferTagMask = 0x2AA0;  // Common bits a recorded buffer tracks
constexpr u32 TilePredication = 0x2AB4;    // SetPredication / SetCommandBufferPredication args
constexpr u32 RunPredication = 0x2AB8;
constexpr u32 Flags = 0x2ABC;              // bytes 0x2ABC-0x2ABF, see below
constexpr u32 Flags1 = 0x2ABD;
constexpr u32 Flags2 = 0x2ABE;
constexpr u32 Flags3 = 0x2ABF;
// TU3: the fields from 0x2E30 to 0x3390 are 8 bytes further on.
constexpr u32 ScissorRect = 0x317C;        // SetScissorRect's RECT (katamari-nx: 0x318C->0x317C)
constexpr u32 IndexBuffer = 0x308C;  // katamari-nx: 0x309C->0x308C
constexpr u32 RenderTargets = 0x3090;      // [4] (katamari-nx: 0x30A0->0x3090)
constexpr u32 DepthStencil = 0x30A0;  // katamari-nx: 0x30B0->0x30A0
constexpr u32 StreamSources = 0x30A4;      // [16] (katamari-nx: 0x30B4->0x30A4)
constexpr u32 StreamStrides = 0x30E8;      // u8[16], stride / 4 (katamari-nx: 0x30F8->0x30E8)
constexpr u32 Textures = 0x30F8;           // [26] (katamari-nx: 0x3108->0x30F8)
constexpr u32 Predication = 0x319C;        // tile predication of the next draws, ~0 none (katamari-nx: 0x31AC->0x319C)
constexpr u32 RunPredicationState = 0x31A0;  // katamari-nx: 0x31B0->0x31A0
constexpr u32 PredicationSet = 0x31A4;     // 1 while SetPredication's mask is non-zero (katamari-nx: 0x31B4->0x31A4)
constexpr u32 TilingSurfaces = 0x31B0;     // the 4 targets and depth BeginTiling bound (katamari-nx: 0x31C0->0x31B0)
constexpr u32 TileCount = 0x31C4;  // katamari-nx: 0x31D4->0x31C4
constexpr u32 TileRects = 0x31C8;          // D3DRECT[TileCount] (katamari-nx: 0x31D8->0x31C8)
constexpr u32 TileOrigins = 0x32B8;        // per tile, x & ~31, y & ~31 (katamari-nx: 0x32C8->0x32B8)
constexpr u32 TilingExtent = 0x3374;       // widest and tallest tile edge (katamari-nx: 0x3384->0x3374)
constexpr u32 CommandBuffer = 0x34B4;      // the D3DCommandBuffer being recorded (katamari-nx: 0x34CC->0x34B4)
constexpr u32 SideBuffer = 0x4140;  // katamari-nx: 0x4158->0x4140
constexpr u32 AutoDepthStencil = 0x39D0;   // InitializePresentationParameters' surfaces (katamari-nx: 0x39E8->0x39D0)
constexpr u32 AutoFrontBuffer = 0x39D4;  // katamari-nx: 0x39EC->0x39D4
constexpr u32 AutoBackBuffer = 0x39D8;  // katamari-nx: 0x39F0->0x39D8
}  // namespace off

// dmc_devil-nx (527367bb; its remap missed literal copies of moved fields, BUGLOG DMC-17): the fields d3d.h names too
// are one place. These check equality, not values: a port that remaps one copy and not the other stops at the build.
static_assert(off::Ring == offsetof(d3d::Device, m_pRing));
static_assert(off::FenceTag == d3d::kDeviceOffsetFenceTag);
static_assert(off::Flags1 == d3d::kDeviceOffsetSwapFlags);
static_assert(off::IndexBuffer == d3d::kDeviceOffsetIndexBuffer);
static_assert(off::RenderTargets == d3d::kDeviceOffsetRenderTargets);
static_assert(off::DepthStencil == d3d::kDeviceOffsetDepthStencil);
static_assert(off::StreamSources == d3d::kDeviceOffsetStreamSources);
static_assert(off::StreamStrides == d3d::kDeviceOffsetStreamStrides);
static_assert(off::Textures == d3d::kDeviceOffsetTextures);
static_assert(off::Predication == d3d::kDeviceOffsetPredication);
static_assert(off::CommandBuffer == d3d::kDeviceOffsetCommandBuffer);
// nfsmw-nx (2026-12-09): the tiling bit of Flags (backend/queued.cpp and guest/command_buffers.cpp read it).
constexpr u8 kFlagsTiling = 0x20;
#endif  // NFSMW_MOTOR_BASE

// Flags (0x2ABC) bits: 0x01 the draws that follow run in each tile's pass,
// 0x08/0x04 command buffer recording modes, 0x10/0x20 tiling, 0x80 no GPU
// hardware. Flags1 (0x2ABD): 0x02 fences complete as they are written, 0x20
// the device's command memory ran out.
constexpr u8 kFlagsNoHardware = 0x80;
constexpr u8 kFlags1ImmediateFences = 0x02;

// Ring stub and fences (hooks/device.cpp).
void RewindRing(Device device);
// CDevice::KickOff: ends the device's batch of work (and its fence).
u32 KickOff(u32 device_va);
// CDevice::BlockOnFence(Fence, Type, NoKick=FALSE).
void BlockOnFence(u32 device_va, u32 fence);
// The title device D3D internals reach through VdGlobalDevice.
u32 GlobalDevice();
// D3DDevice_Swap (D3DDevice_Present ends with it).
void Swap(u32 device_va, u32 front_buffer, u32 parameters);
// CDevice::SetFence on its own (EndTiling's): the current fence covers the
// work so far, and the device moves on to the next.
void SetFence(u32 device_va);

// Resources (hooks/resource.cpp).
// D3DDevice_CreateSurface(Width, Height, D3DFORMAT, D3DMULTISAMPLE_TYPE,
//     const D3DSURFACE_PARAMETERS*): the new surface, or 0.
u32 CreateSurface(u32 width, u32 height, u32 format, u32 multisample, u32 parameters_va);
// Port 951: D3DDevice_CreateTexture(Width, Height, Depth, Levels, Usage, D3DFORMAT, D3DPOOL, D3DRESOURCETYPE): the new texture, or 0
// (the automatic front buffer; hooks/resource.cpp).
u32 CreateTexture(u32 width, u32 height, u32 depth, u32 levels, u32 usage, u32 format, u32 pool, u32 type);
// D3DResource_AddRef (a texture level's first reference is one on its texture).
u32 AddRefResource(u32 resource);

// Device state (d3d_native_state.cpp).
void SetRenderState(Device device, u32 state, u32 value);
void SetSamplerState(Device device, u32 sampler, u32 state, u32 value);
// ssasr-nx (2026-11-26, batch 4 #10, #11): the hooked states' setters with the state fixed (d3d_native_state.cpp).
template <u32 State>
void SetRenderStateFixed(Device device, u32 value);
template <u32 State>
void SetSamplerStateFixed(Device device, u32 sampler, u32 value);
// The getters of N&B's state tables (field 0): the value as D3D reports it.
u32 GetRenderState(Device device, u32 state);
u32 GetSamplerState(Device device, u32 sampler, u32 state);
// InitializeApiState's walk of the default render and sampler state tables.
void InitializeStateTables(Device device);
void SetTexture(Device device, u32 sampler, u32 texture);
void SetStreamSource(Device device, u32 stream, u32 vertex_buffer, u32 offset, u32 stride);
void SetIndices(Device device, u32 index_buffer);
void SetVertexDeclaration(Device device, u32 declaration);
void SetVertexShader(Device device, u32 shader);
void SetPixelShader(Device device, u32 shader);
void SetViewport(Device device, float x, float y, float width, float height, float min_z,
                 float max_z);
void SetViewport(Device device, u32 viewport_va);  // D3DVIEWPORT9*
void SetScissorRect(Device device, i32 left, i32 top, i32 right, i32 bottom);
void SetRenderTarget(Device device, u32 index, u32 surface);
void SetDepthStencilSurface(Device device, u32 surface);
void SetSurfaceInfo(Device device, u32 surface);
void SetPredication(Device device, u32 mask);
void SetCommandBufferPredication(Device device, u32 tile_predication, u32 run_predication);
void SetShaderGPRAllocation(Device device, u32 flags, u32 vertex_count, u32 pixel_count);
void CleanupGprAllocationSetup(Device device);
void SetScreenExtentQueryMode(Device device, u32 mode);
void UnsetAll(Device device);
// ResetAllState: every piece of state dirty.
void ResetAllState(Device device);
// Recomputes Flags bit 0: the draws that follow run in each tile's pass.
void UpdateTilePredicated(Device device);
// True when the bound targets are the ones BeginTiling bound (or none).
bool TilingBoundSurfaces(Device device);
// What D3D does with a resource the device stops using: it is busy until the
// current fence (a recorded buffer's resource list is the GPU's; left out).
void TagResourceFence(Device device, u32 resource, bool read_fence);
// pgr4-nx (2026-12-10, A/B 598): the setters' header sequence turns over (this frame's becomes the last frame's), at
// the Swap, on the thread that draws (d3d_native_state.cpp, renut_header_prefetch_ahead).
void HeaderSeqFrame();
void RefSeqFrame();  // d3d/hooks/resource.cpp (renut-ultimate, 2026-12-18, A/B 701 / 703)
// D3D's InvalidateConstants (0x82634B90) and its waiting variant (0x82640010,
// D3DDevice_BlockUntilIdle).
void InvalidateConstants(Device device);
void InvalidateConstantsAndWait(Device device);

// Clear and Resolve (d3d_native_state.cpp): the device work of the calls; the
// clear and the copy themselves are the renderer's (queued.h).
struct Rect {
  i32 x1, y1, x2, y2;
};
// D3DDevice_ClearF (0x8224F110, D3D::ClearF 0x821F2750); no rect: the bound
// target's (or the tiling extent's).
void Clear(Device device, u32 flags, const Rect *rect);
// D3DDevice_Resolve (0x821FC7A0).
void Resolve(Device device, u32 flags, u32 dest_texture, float clear_z, u32 clear_stencil,
             u32 parameters);
// D3DDevice_BeginExport (0x82237FE8) / D3DDevice_EndExport (0x82237D80): a
// memexport stream's destination, Index, is Resource.
void BeginExport(Device device, u32 index, u32 resource, u32 flags);
void EndExport(Device device, u32 index, u32 resource, u32 flags);

// blur-nx (2026-11-10/11, port 76; its key 213: blur_renut_occlusion_queries; d3d/hooks/state.cpp): an issued occlusion
// query's sample blocks answered as the reference's GPU answers them (1000 samples passed), before the game's
// D3DQuery_GetData reads them; false when the key is off or the query is not an issued occlusion query. A game wires it
// with RENUT_D3DQUERY_GETDATA_HOOK(sub_<its GetData>) in d3d/hooks/state.cpp's hook list. QueryBlockPhysical: a block's
// physical address as GetData forms it from a pointer of the query.
u32 QueryBlockPhysical(u32 pointer);
bool AnswerOcclusionQuery(u32 query);
// Port 395 (Gears-NX, renut_occlusion_real): a port's D3DQuery_Issue hook (d3d/hooks/state.cpp RENUT_D3DQUERY_ISSUE_HOOK).
void NoteOcclusionIssue(u32 query, u32 flags);
// pgr3-nx (2026-12-01): the newest of a query's pairs the GPU has written, in guest samples (d3d/hooks/state.cpp).
enum OcclusionAnswer : int {
  kOcclusionOff = -3,      // real queries off: answer as before
  kOcclusionStale = -2,    // issued, nothing in for a second: answer as without real queries
  kOcclusionNever = -1,    // never issued: S_OK with no counts, as the console's D3D
  kOcclusionPending = 0,   // issued, not in yet: S_FALSE
  kOcclusionIn = 1,        // 'samples' holds the GPU's count
};
int OcclusionLatest(u32 query, u32 &samples);
bool RealOcclusionOn();
// Port 550 (renut_edram_stencil): render thread, State().mutex held: the renderer's own draws between these two are kept
// out of a game query open around them (d3d/hooks/state.cpp).
void OcclusionExcludeBeginLocked();
void OcclusionExcludeEndLocked();

}  // namespace renut::gpu::native
