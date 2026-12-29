/**
 * @file    gpu/render/textures.cpp
 */
#include "renut_engine/gpu/render/present_alias_rule.h"  // port 1252 (tested: tools/tests/present_alias_rule_test.cpp)
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/render/alpha_rule.h"  // port 1547 (tested: tools/tests/alpha_proof_test.py)
#include "renut_engine/gpu/render/texture_whole_rule.h"  // port 1094 (tested: tools/tests/texture_whole_rule_test.cpp)
#include "renut_engine/gpu/render/content_check_rule.h"  // port 1430 (tested: tools/tests/content_check_rule_test.cpp)
#include "renut_engine/gpu/render/sampler_key_rule.h"  // port 1438
#include "renut_engine/gpu/render/frame_objects.h"  // port 1563 (tested: tools/tests/frame_objects_test.py)
#include "renut_engine/gpu/render/page_map.h"  // port 1435 (tested: tools/tests/page_map_test.cpp)
#include "renut_engine/gpu/render/memo_check.h"  // port 1439: renut_memo_check
#include "cpu/card_reach.h"  // port 2092
#include "renut_engine/gpu/render/pass_counts.h"  // port 1620 (kPassDestsWhole: port 1624)
#include "renut_engine/gpu/render/swizzle_mapping_rule.h"  // port 1436 (tested: tools/tests/swizzle_mapping_rule_test.cpp)
#include "renut_engine/gpu/render/resolved_va_table.h"  // port 618
#include "renut_engine/gpu/render/untile_tiles.h"  // port 1265
#include "renut_engine/gpu/render/untile_row.h"  // port 530
#include "renut_engine/gpu/render/gpu_untile.h"  // port 1187
#include "renut_engine/gpu/render/alt_resolve_rule.h"  // port 972
#include "renut_engine/gpu/render/level_texture_rule.h"  // port 1078
#include "renut_engine/gpu/render/resolve_component_rule.h"  // port 1172
#include <rex/latched_switch.h>  // port 459
#include <rex/kernel/xboxkrnl/io_hooks.h>  // pgr3-nx (2026-12-03): WaitAsyncReadsOver
#include "renut_engine/gpu/stage_census.h"  // blur-nx (2026-11-17, the Renut audit's census)
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch)

#include <algorithm>
#include <array>  // port 257
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <xxhash.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"

#include <atomic>
#include <condition_variable>  // port 171
#include <functional>
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/graphics_options.h"
#include "renut_engine/gpu/backend/video.h"
#include <rex/cvar.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // port 506: Deko3DReleaseEmptyImageChunks, Deko3DRegionGiveBack
#endif

// Port 397 (Fable 2 NX, 2026-11-26): a lock-driven texture's hash checked at every check, not only while watched (the 8
// frames after an unlock) or when a verify is due. Fable 2's video decoder locks and unlocks a video's luma plane once
// as it starts, then writes it without a lock: outside the watched frames the plane kept the end of the fade-in until
// the next verify (12 to 36 frames on the Switch), and the two planes the video alternates flickered. CheckedHash
// costs little while the store cards prove the pages unwritten (the base's default); a port without them may turn it
// off.
// Port 476 (2026-12-01; the idea from Thorhax's usf4-nx, usf4_renut_static_linear_textures, its
// docs/deko3d-renderer-usf4.md section 6, measured on the console: 11.3 GB hashed every 10 s down to 0.7 GB, the render
// thread 6.4 -> 2.8 ms a frame). On by default at the user's word (2026-12-01: "try and make most of them on by
// default please"). See RefreshLinearLocked.
// Port 614 (f3-nx v1.0.2, YottaImoto/F3NX 5c276b60, its textures.cpp of 2026-12-07): a depth resolve destination read
// as 8_8_8_8 through its own address (the device's fetch constant giving another format than its header: Fallout 3
// resolves its depth into a D24FS8 texture and its blur and depth of field read it as 8_8_8_8). Its words are what the
// read wants (DepthWordsSource), as for another header over that memory; but at the same address the resolve destination
// was dropped for "a fetch of other data" with its words, and the read got guest memory the resolve never wrote (the birth
// scene's people blurred like the background, see-through). Now the read takes a slot of its own (address | 2), made
// from the words by a copy (not the words' view: FNV-NX's console GPU stalled right after the first such read through
// it, its 456df7cd), and the resolve destination stays. Exact: the 360 reads the memory the resolve wrote. false: the
// destination dropped and the read made from guest memory, as before.
REXCVAR_DEFINE_BOOL(f3_depth_resolve_own_address_read, true, "Renut",
                    "A depth resolve destination read as 8_8_8_8 through its own address gets a texture of its own made "
                    "from the resolve's words, and the destination stays (f3-nx). false: the destination dropped and "
                    "the read made from guest memory, which the resolve never wrote")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 628 (nier-nx 5b4f501f, 2026-12-08): a 2D colour resolve destination whose texture has mipmaps gets the texture's
// levels, and a resolve into a level lands in that level (render/draw.cpp CopyResolveIntoLevelLocked). NieR's
// luminance pyramid (512x512, levels 0-8, each drawn from the level above and resolved into its own) had one level: the
// resolves into the others were dropped and each small level's draw read level 0's whole image (the exposure jumped,
// the scene flickered). Only with banjo_renut_host_mips off (that key gives a destination host levels of its own, at
// scales above 1x, rebuilt after every resolve). false: one level, as before.
REXCVAR_DEFINE_BOOL(nier_resolve_dest_levels, true, "Renut",
                    "A 2D colour resolve destination whose texture has mipmaps gets the texture's levels, so a resolve "
                    "into a level lands in it (with banjo_renut_host_mips off; nier-nx). false: one level, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1078 (kanelynch-nx and spongebob-nx, both from Transformers3DOTM-NX's transformers_renut_level_textures; 2026-12-26): see
// GetResolveLevelTextureLocked. Not the same pixels as before: the console's.
REXCVAR_DEFINE_BOOL(renut_resolve_level_textures, true, "Renut",
                    "A colour resolve into mip level 1 or above of a 2D texture (a bloom or luminance pyramid) writes a "
                    "one-level texture of its own, and a fetch that can read that level only reads it, as on the console. "
                    "false: such a resolve is left out (nier_resolve_level_host_skip) unless the destination has the "
                    "guest's levels (nier_resolve_dest_levels), and the fetch reads level 0. In-run A/B 878")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_static_linear_textures, true, "Renut",
                    "A linear (CPU-written) texture whose whole guest data hashed the same at 60 checks in a row is "
                    "checked by its sampled hash (its ends and eight spans) each frame and by its whole hash every "
                    "16th frame (staggered by address); any change found sends it back to the whole hash every "
                    "frame. Only in a build without store cards (with them, unchanged pages are not hashed at all). "
                    "Not exact: a CPU write the samples miss shows up to 16 frames late (a glyph atlas, a decal "
                    "map); false = the whole hash every frame, as before");
REXCVAR_DEFINE_BOOL(renut_lock_textures_always_checked, true, "Banjo/Renut",
                    "A texture the CPU locked is hash-checked at every bind, not only in the 8 frames after an unlock "
                    "(Fable 2 NX: video planes written without a lock flickered). Cheap with the store cards on. false: "
                    "only while watched or when a verify is due, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 395 (Gears-NX, 2026-11-20): see the upload's direct path (Vulkan only).
REXCVAR_DEFINE_BOOL(renut_vulkan_upload_rows, true, "Banjo/Renut",
                    "PC, Vulkan: a texture upload whose bytes need no conversion goes through the row buffer, not swapped "
                    "in place in the staging (write-combined there: Gears-NX's uploads 41-142 ms, under 5 after). "
                    "false: in place, as before. deko3d is not affected")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 407 (2026-11-30; Fable 2 NX, github.com/Ad0ky/Fable-2-Recomp Fable2NX c9217e51, its fix of 2026-11-14 for the
// logo's flashes): textures.h NoteTextureLockRange.
REXCVAR_DEFINE_BOOL(renut_lock_whole_hash, true, "Renut",
                    "A tiled texture whose guest memory a CPU lock overlapped since its last check is hashed whole, "
                    "not by its sampled ends and probes (which can miss a new video frame that differs in few texels: "
                    "Fable 2 NX's logo). false: the sampled hash, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 418 (sleeping-dogs-nx): textures.cpp SwizzleMapping's two-component formats.
REXCVAR_DEFINE_BOOL(renut_two_component_swizzle, true, "Renut",
                    "A two-component texture (8_8, 16_16, 16_16_FLOAT, 32_32_FLOAT, DXN) fetched in Z or W reads its "
                    "second component there, as the Xbox 360 does (RGGG). false: 0 and 1 from the host view, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1172 (mf2_nx, MasaGratoR, 2026-12-26; resolve_component_rule.h).
REXCVAR_DEFINE_BOOL(renut_resolve_a8_alpha, true, "Renut",
                    "A colour resolve into an 8-bit one-component texture reads back the component the Xbox 360 copies: "
                    "alpha for an A8 texture (and guest format 8_A), blue for 8_B, red otherwise. false: as before (an A8 "
                    "read the target's blue)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 482 (2026-12-02; sleeping-dogs-nx v1.0.5, 13ecffb8, its Dynamic Resolution texture flicker fix). Exact: a cache
// answer is reused only for the ratio it was made at.
REXCVAR_DEFINE_BOOL(sd_renut_scale_ratio_keys, true, "Renut",
                    "The sampler and viewport caches are keyed on a scale code's ratio as well as the code: dynamic "
                    "resolution gives codes 4 and 6 new ratios at run time, and a resolve destination's sampler "
                    "(its LOD range log2 of the ratio) made at the old one was reused, flickering ground textures in "
                    "Sleeping Dogs. false: the code alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// (port 823's keys at file scope, as draw.cpp declares renut_cube_twin: defined inside renut::gpu they did not link)
// Port 823 (tekken6-nx, 2026-11-25): renut_cube_twin. A 2D texture a shader samples as a cube (a game binding a 2D texture to
// a cube fetch: Xenos then reads the face's coordinates on the one image) gets a cube twin, its image on all six faces. Off
// (the default): the slot keeps the null cube, as before.
REXCVAR_DEFINE_BOOL(renut_cube_twin, false, "Banjo/Renut",
                    "A 2D texture a shader samples as a cube (a game binds it to a cube fetch) is given a cube made of "
                    "it (the image on all six faces) instead of the null cube (tekken6-nx: Azazel's crystal body). Needs "
                    "a shader package made with the translator's cube flags (port 823); at most renut_cube_twin_max "
                    "twins. false: the null cube, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_cube_twin_max, 64, "Banjo/Renut",
                     "renut_cube_twin: the most cube twins alive at once (each is a six-layer copy of its 2D texture); "
                     "past it the null cube is kept")
    .range(1, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 972 (spacemarine-nx c6c5d7a5, its "alt-format resolve cache"; hardened; docs/ultimate-fixes.md): OFF by default (not
// measured alone, not run on the console from here). A resolve destination that alternates between two host formats at one
// address (Space Marine: R16F, then R8G8B8A8; 227-1,096 remakes in 10 s) is parked, not retired, when the format changes, and
// taken back when it changes again: no new image and no barrier drain. At most 16 textures and 48 MB (render/alt_resolve_rule.h).
REXCVAR_DEFINE_BOOL(spacemarine_renut_resolve_alt_cache, false, "SpaceMarine/GPU",
                    "A resolve destination remade only because its host format changed (the same address, description, "
                    "scale and size) is parked and taken back when its format comes round again, instead of retired and "
                    "made again (at most 16 textures, 48 MB). Off by default, not measured alone. false: remade, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1066 (clos2-nx, jetstrike94, 2026-12-26): the same cache for a destination that alternates between two scales.
REXCVAR_DEFINE_BOOL(renut_resolve_alt_scale, true, "Renut",
                    "Port 1066: a colour resolve destination that would be made again only because its scale changed (the same "
                    "address, format and description) is parked and taken back when that scale comes round again: a game that "
                    "resolves the scene (at the 3D's lines) and the finished picture (at the display's) into one texture had it "
                    "made twice a frame, each time with a whole copy. The same pixels; at most 16 textures and 48 MB, shared with "
                    "spacemarine_renut_resolve_alt_cache. In-run A/B 866. false: made again, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

// Port 482: sd_renut_scale_ratio_keys, latched.
bool LatchScaleRatioKeys() {
  return ::rex::LatchedFlag(g_pass_state.scale_ratio_keys, [] { return bool(REXCVAR_GET(sd_renut_scale_ratio_keys)); });
}

// Port 407: renut_lock_whole_hash, latched.
inline bool LockWholeHash() {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(renut_lock_whole_hash)); });
  return on;
}

// Port 397: renut_lock_textures_always_checked, latched.
inline bool LockTexturesAlwaysChecked() {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(renut_lock_textures_always_checked)); });
  return on;
}

// sasrt-nx (2026-11-21, sasrt_resolve_remake_carry; port 257): render/draw.cpp, a resolve destination's content drawn
// into the texture made again for it.
bool SasrtCarryResolveContentLocked(HostTexture *from, HostTexture *to);

namespace {

// Fetch constant bits that describe the texture data (not sampling).
constexpr u32 kDescMask[6] = {
    0xFFC003FFu,  // type, signs, pitch, tiled (not clamp modes)
    0xFFFFFFFFu,  // format, endian, stacked, base address
    0xFFFFFFFFu,  // size
    0x0007FFFFu,  // number format, swizzle, exponent adjust (not filters)
    0x000003FCu,  // mip min / max level
    0xFFFFFE00u,  // dimension, packed mips, mip address (not border color)
};

constexpr uint32_t kMaxTextureSize = 8192;

std::unordered_map<u32, std::unique_ptr<HostTexture>> g_textures;
// Port 823 (tekken6-nx, 2026-11-25): the texture (and fetch swizzle) behind each bindless slot of a texture made from guest data
// or a swizzle view of it, for CubeTwinSlotLocked.
std::unordered_map<uint32_t, std::pair<HostTexture *, u32>> g_slot_owner;
// Port 1437 (host code round, 2026-12-27): only CubeTwinSlotLocked reads it, and only with renut_cube_twin (off by default):
// without the key no entry is made for each texture and view, nor looked for when one goes.
bool CubeTwinOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  return ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_cube_twin)); });
}
void NoteSlotOwner(uint32_t slot, HostTexture &t, u32 swizzle) {
  if (CubeTwinOn()) [[unlikely]]
    g_slot_owner[slot] = {&t, swizzle};
}
void ForgetSlotOwner(uint32_t slot) {
  if (CubeTwinOn()) [[unlikely]]
    g_slot_owner.erase(slot);
}
uint32_t g_cube_twins_alive = 0;  // port 823: renut_cube_twin_max

// Recent g_textures entries by VA: BindTextureLocked looks up every texture
// of every draw. The map's nodes stay put until erased (ReleaseHostTextureLocked
// drops the entry here first).
struct TextureMemo {
  u32 va = 0;
  std::unique_ptr<HostTexture> *slot = nullptr;
};
constexpr u32 kTextureMemoBits = 10;
TextureMemo g_texture_memo[1u << kTextureMemoBits];

inline u32 TextureMemoPlace(u32 texture_va) { return (texture_va * 0x9E3779B1u) >> (32 - kTextureMemoBits); }
TextureMemo &TextureMemoFor(u32 texture_va) { return g_texture_memo[TextureMemoPlace(texture_va)]; }
// Where the VA's entry is kept (port 1439): there, or with renut_memo_check on half the table away, where no look-up of its own
// finds it (nor another VA's: the VA is compared), so that every look-up takes the way that compares.
TextureMemo &KeptTextureMemo(u32 texture_va) {
  return g_texture_memo[TextureMemoPlace(texture_va) ^ (MemoMark() ? 1u << (kTextureMemoBits - 1) : 0u)];
}
void ForgetTextureMemo(u32 texture_va) {
  if (TextureMemo &memo = KeptTextureMemo(texture_va); memo.va == texture_va)
    memo = {};
}

// g_textures[texture_va], through the memo. Port 1437 (host code round, 2026-12-27): its answer in line, the map apart.
[[gnu::noinline]] std::unique_ptr<HostTexture> &TextureSlotInMap(u32 texture_va) {
  TextureMemo &memo = KeptTextureMemo(texture_va);
  const bool kept = memo.slot && memo.va == texture_va;  // (only with renut_memo_check: TextureSlot's test failed)
  if (kept && !MemoCheckDue(kMemoTextureSlot)) [[unlikely]]
    return *memo.slot;
  auto &slot = g_textures[texture_va];
  if (kept) [[unlikely]]
    MemoCompare(kMemoTextureSlot, memo.slot == &slot, texture_va, MemoWord(memo.slot), MemoWord(&slot));
  memo = {texture_va, &slot};
  return slot;
}
[[gnu::always_inline]] inline std::unique_ptr<HostTexture> &TextureSlot(u32 texture_va) {
  const TextureMemo &memo = TextureMemoFor(texture_va);
  return memo.slot && memo.va == texture_va ? *memo.slot : TextureSlotInMap(texture_va);
}
// Depth resolve destinations with guest words, by base address (4 KB pages).
// Port 1435 (host code round, 2026-12-27): this table and the next are flat (render/page_map.h): each bind and each resolve
// asks them, and an unordered_map's answer is a division and two pointers followed.
PageMap<HostTexture *> g_depth_words;
// Port 1624: textures.h KeptResolveDest. The entry of 'page' in g_resolve_targets (below) is another destination now: the kept ones of
// that page are looked up again.
[[gnu::noinline]] void ResolvePageChangedLocked(u32 page) {
  for (u32 i = 0; i < std::size(g_kept_resolve_dests); ++i)
    if (g_kept_resolve_dest_pages[i] == page)
      g_kept_resolve_dests[i].epoch = 0;
}
// 't' leaves its address: no kept answer names it (its page is its header's, as theirs; a texture that is no destination is none's
// answer, so a level that streams its textures in and out leaves them all).
inline void ResolveDestGoesLocked(const HostTexture &t) {
  if (t.render_target)
    ResolvePageChangedLocked(t.base_page);
}
// The last resolve destination into each base address (4 KB pages): D3D
// textures are views of memory, and a game may resolve through one header and
// sample the same memory through another.
PageMap<HostTexture *> g_resolve_targets;
// sasrt-nx (2026-11-20, sasrt_resolve_alias_previous; port 257): the resolve destinations a page's entry held before the
// current one (two at most, newest first). SASRT's menus resolve an RGBA8 and an FP16 image of one size into the same
// memory: with the RGBA8 one the page's entry, the FP16 read found another format and was made from guest memory the GPU
// never wrote (a one-frame flash). Off in the base: banjo-nx saw no effect in N&B, and neither answer is the 360's.
REXCVAR_DEFINE_BOOL(sasrt_resolve_alias_previous, false, "SASRT/Graphics",
                    "A texture read of memory a resolve wrote, in another format than the page's latest resolve, takes "
                    "an earlier resolve destination of that page with its own description (format, size, memory) instead "
                    "of a texture made from guest memory the GPU never wrote (sasrt-nx's menus' one-frame flash, "
                    "2026-11-20). Off by default outside sasrt-nx")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::unordered_map<u32, std::array<HostTexture *, 2>> g_resolve_targets_previous;
// sasrt-nx (2026-11-21, sasrt_resolve_remake_carry; port 257): a resolve destination made again only for another scale
// or size (a dynamic resolution step) lost its content (a new image, discarded), where the console's memory keeps it. A
// destination with a part the game resolves only now and then lost that part: SASRT's 3-4 player far shadow cascades
// (the bottom half of one 512x1024 image, resolved only at the race's start) read NaN, 3.4e38 or old depths and drew
// flat dark. Now the old image is drawn (point sampled, scaled) into the new one, then retired. Console-verified in
// sasrt-nx (run 337).
REXCVAR_DEFINE_INT32(sasrt_resolve_remake_carry, 1, "SASRT/Graphics",
                     "A resolve destination made again for another render scale or size keeps its content: the old "
                     "image is drawn (scaled) into the new one before it is retired (sasrt-nx 2026-11-21: far shadow "
                     "cascades resolved only at a race's start were lost at the dynamic resolution's steps). 1 depth "
                     "destinations, 2 colour ones too, 0 off (the new image's content undefined, as before)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_resolve_carried = 0, g_resolve_carry_failed = 0;
std::unordered_map<uint64_t, uint32_t> g_samplers;  // sampler key -> slot
// Port 482 (sd_renut_scale_ratio_keys): the samplers of a scaled LOD (Factor > 1: maxLOD is log2 of the ratio) by
// their key and the ratio; g_samplers keeps the others, so a code whose ratio fell to 1 or below never gets one of
// these. g_scaled_any: the first such slot of each key, the answer when the table is full (what the code alone gave).
struct ScaledSamplerKey {
  uint64_t bits = 0, ratio = 0;
  bool operator==(const ScaledSamplerKey &) const = default;
};
struct ScaledSamplerKeyHash {
  size_t operator()(const ScaledSamplerKey &k) const noexcept {
    uint64_t h = k.bits ^ (k.ratio * 0x9E3779B97F4A7C15ull);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    return size_t(h);
  }
};
std::unordered_map<ScaledSamplerKey, uint32_t, ScaledSamplerKeyHash> g_scaled_samplers;
std::unordered_map<uint64_t, uint32_t> g_scaled_any;
std::vector<std::unique_ptr<plume::RenderSampler>> g_sampler_objects;
uint64_t g_frame = 1;

// Resources D3D::UnlockResource was called on since the last bind that
// looked (NoteTextureUnlocked; any thread, hence the lock of its own).
std::mutex g_unlocked_mutex;
std::vector<u32> g_unlocked;
// Port 1433 (host code round, 2026-12-27): g_unlocked holds something. Stored under the mutex, read without it: every
// linear texture's check and every frame took the mutex to find the list empty. A reader that must see an unlock (its draw
// was queued after it) has it by that queue's order, as it had the list.
std::atomic<bool> g_unlocked_any{false};
// Port 1095 (clos2-nx's renut_unlock_recheck, from its Dragon Age II port; 2026-12-26; hardened): a texture's content is
// checked at its first use in a frame, so what the CPU wrote between two draws of one frame (a glyph atlas gaining letters
// between two lines of text) showed a frame late. Of the textures unlocked, those already checked in this frame wait here
// for the next draw (RecheckUnlockedTexturesLocked). At most kRecheckBytes a frame are looked at again: a game that locks
// large textures many times a frame gets the rest at the next frame, as before.
REXCVAR_DEFINE_BOOL(renut_unlock_recheck, true, "Renut",
                    "A texture the CPU locked and wrote after its check of this frame is checked again before the next "
                    "draw, so that draw has the new content as on the 360 (clos2-nx: letters missing from a glyph atlas "
                    "for a frame). At most 32 MB of textures a frame. false: from the next frame on, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool UnlockRecheckOn() {
  static const bool on = REXCVAR_GET(renut_unlock_recheck);
  return on;
}
std::vector<u32> g_recheck;  // render thread
constexpr uint64_t kRecheckBytes = 32ull << 20;

// The bindless table filling up (past kEvictPressureSlots of its slots), or
// video memory nearing the budget the OS gives the process (past
// kEvictMemoryShare of it): host textures not bound or resolved into for
// kEvictIdleFrames go, checked every kEvictCheckFrames, and are made again
// from guest memory if bound later. Resolve destinations hold what only the
// GPU has and wait kEvictIdleGpuFrames. The section pools' textures normally
// go with their memory (ReleaseHostTexturesInMemoryLocked); this catches
// whatever else piles up: at 4K, resolve destinations of levels played
// earlier (2.2 GB of them after a few levels, 2026-10-15), while past the
// budget the OS moves allocations out to system memory and the frame rate
// sinks until it frees them.
constexpr uint64_t kEvictCheckFrames = 120;
constexpr uint64_t kEvictIdleFrames = 600;
constexpr uint64_t kEvictIdleGpuFrames = 3600;
constexpr uint32_t kEvictPressureSlots = kTextureDescriptorCount * 3 / 4;
constexpr double kEvictMemoryShare = 0.85;
// sasrt-nx (2026-11-09 night; port 58): EvictIdleTexturesLocked. OFF by default: with it on (1800) every docked race of
// SASRT's hung the GPU 80-150 s in (runs mem14, mem15, home_test: "a fence has not signalled", screen capture and HOME
// dead), 4-5 s after a batch of these releases; off, two races clean. Root cause not found (SASRT's follow-up):
// ReleaseHostTextureLocked retires and bumps the binding epochs, and the fast bind paths check them. Do not turn on
// before that is found. (On the Switch the driver budget is 0, so before this the backstop below never ran there.)
REXCVAR_DEFINE_INT32(sasrt_texture_long_idle_frames, 0, "SASRT/Graphics",
                     "Host textures no draw bound for this many frames are released even with the GPU budget and the "
                     "bindless table fine (made again from guest memory if bound again); 0: only under pressure, as "
                     "before. KNOWN TO HANG THE GPU on the Switch (SASRT, 1800): leave 0")
    .range(0, 1000000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-16, port 145; tw2de_nx's of 2026-11-13, ON at the user's word: "port the speed ups as on by
// default"): UploadDirtyRowsLocked.
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_texture_rows, true, "Banjo/Renut",
                    "tw2de_nx (exact): a CPU-written (linear, dynamic) texture is uploaded only in the rows whose memory "
                    "pages were written since its last upload (the store cards), not whole every frame (tw2de_nx: two "
                    "768x256 RGBA32F textures written in turn, 3 MB a frame read, swapped and uploaded). Same texels. "
                    "false: the whole texture every frame, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 920 (evil_within-nx dbd9f88a, 378b793d, "MegaTexture dirty uploads"): UploadDirtyRowsLocked for the textures it leaves
// whole: block-compressed ones and ones with mip levels (a linear 2D texture, any block size, each level's dirty block-row
// runs, a level with many runs or most of it written as one run; levels with clean pages skipped). The peer's version
// replaced the old function; here it is a second function chosen by banjo_renut_dynamic_texture_rows_blocks.
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_texture_rows_blocks, false, "Banjo/Renut",
                    "banjo_renut_dynamic_texture_rows for more textures (exact): a CPU-written linear 2D texture with "
                    "block-compressed texels or mip levels is uploaded in its dirty block-rows (per level) too, not whole "
                    "(evil_within-nx's MegaTexture page tables and caches). Same texels. Needs banjo_renut_dynamic_texture_rows. "
                    "false: those textures are uploaded whole, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 171 (from fnxf_xiii, its notes of 2026-10-28 and 11-05): see UntileHelpers.
REXCVAR_DEFINE_BOOL(banjo_renut_untile_helpers, true, "Banjo/Renut",
                    "A large texture level (256 KB of guest blocks or more) untiled by the render thread and two helper "
                    "threads (cores 0 and 2, the render thread's priority) in bands (fnxf_xiii: a 4096x4096 DXT1 level "
                    "38 ms on the render thread alone). The same bytes. false: the render thread alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 168 (from fnxf_xiii, its note of 2026-11-05): see ParkLocked. Port 181: off by default. Blur's bisect first
// blamed it for ghosting and grain in its races; Blur corrected that the same day: the artifact came from slow
// PGO-instrumented builds (about 15 fps) and showed with the park off too. The park took back no texture in Blur or in
// Katamari (no "[park]" line), so it stays off for no gain there (docs/off-by-default.md section 3b); a game that
// uploads again textures it had (fnxf_xiii: 35 uploads in one frame) turns it on in its toml.
REXCVAR_DEFINE_BOOL(banjo_renut_texture_park, false, "Banjo/Renut",
                    "A host texture replaced at its address by another description is kept (up to 64, 96 MB, all "
                    "dropped when memory or the bindless table runs low) and taken back when that address asks for the "
                    "same layout and content again, instead of uploading it again (fnxf_xiii: 35 uploads of 36.7 MB in "
                    "one frame, all content a host texture had already). Off by default (port 181): no texture taken "
                    "back in Blur or Katamari. false: retired at once, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 161 (from fnxf_xiii): see VertexTextureBarrierLocked. A fix, so off by default here (fnxf_xiii: on).
REXCVAR_DEFINE_BOOL(banjo_deko3d_vertex_texture_barrier, false, "Banjo/Renut",
                    "deko3d: a draw whose vertex shader samples textures waits for all earlier GPU work when anything "
                    "was rendered or resolved since (a vertex shader read a resolve before it had landed)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-17, the Renut audit's #4): Create / Retire.
REXCVAR_DEFINE_BOOL(blur_renut_texture_pool, true, "Banjo/Renut",
                    "blur-nx (audit #4, exact): a render-target image Retire gives back (a resolve destination made "
                    "again) is kept, once the in-flight frames are done with it, and Create takes one of the same "
                    "description instead of making a new image (Blur's race: 65 new images a second, each a GPU "
                    "address mapping, 24 ms of the render thread a second). A new render target's content is undefined "
                    "either way (ResolveTarget discards it). false: every image made new and destroyed, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-13, sasrt-nx's resolve project R2): ResolveTarget.
REXCVAR_DEFINE_BOOL(sasrt_gpu_words_probe_kept, true, "SASRT/GPU",
                    "Renut renderer (sasrt-nx's resolve project R2): a resolve destination made again at the same "
                    "address and host format (a dynamic-resolution step) keeps its depth words state "
                    "(banjo_renut_depth_words_lazy), so a destination whose words nothing reads does not write them for "
                    "another 300 resolves. A late reader is served as before (drawn again from an unchanged source, else "
                    "written from then on). Same pixels")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Linear textures (see BindTextureLocked): how often a lock-driven texture
// is checked for writes that went around an unlock, and a dynamic one for
// having stopped changing; how long after an unlock the content is watched;
// and how many checks in a row must see a change to make a texture dynamic.
constexpr uint64_t kLinearVerifyFrames = 30;
constexpr uint64_t kUnlockWatchFrames = 8;
constexpr uint32_t kDynamicChanges = 2;

uint32_t NullSlot(TextureDimension dimension) {
  switch (dimension) {
  case TextureDimension::Tex3D:
    return kNullTexture3DSlot;
  case TextureDimension::Cube:
    return kNullTextureCubeSlot;
  default:
    return kNullTextureSlot;
  }
}

// Host dimension the shaders sample it as: stacked 2D arrays go through the
// 3D table, like tfetch3D reads them.
TextureDimension HostDimension(const TextureFetch &fetch) {
  if (fetch.Dimension() == TextureDimension::Tex2D && fetch.Stacked())
    return TextureDimension::Tex3D;
  if (fetch.Dimension() == TextureDimension::Tex1D)
    return TextureDimension::Tex2D;
  return fetch.Dimension();
}

// Host layers of a stacked texture: a 2D array view takes two at least.
uint32_t StackedLayers(const HostTexture &t) {
  return std::max(t.depth, 2u);
}

bool AllSigned(const TextureFetch &fetch) {
  for (u32 c = 0; c < 4; ++c) {
    if (fetch.Sign(c) != TextureSign::Signed)
      return false;
  }
  return true;
}

plume::RenderSwizzle ViewSwizzle(uint32_t component) {
  switch (component) {
  case 0:
    return plume::RenderSwizzle::R;
  case 1:
    return plume::RenderSwizzle::G;
  case 2:
    return plume::RenderSwizzle::B;
  case 3:
    return plume::RenderSwizzle::A;
  case 4:
    return plume::RenderSwizzle::ZERO;
  default:
    return plume::RenderSwizzle::ONE;
  }
}

// Host formats with a single component.
bool SingleComponent(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8_UNORM:
  case F::R8_SNORM:
  case F::R16_UNORM:
  case F::R16_SNORM:
  case F::R16_FLOAT:
  case F::R32_FLOAT:
  case F::R32_UINT:
  case F::BC4_UNORM:
  case F::BC4_SNORM:
    return true;
  default:
    return false;
  }
}

// Port 418 (2026-11-30; sleeping-dogs-nx v1.0.3, github.com/BanhMi93P/sleeping-dogs-nx 85306b04; the user: closer to the
// 360, on by default): host formats with two components. The Xenos fetches their second component in Z and W as well
// (RGGG, as Xenia's tables have k_8_8, k_16_16, k_16_16_FLOAT, k_32_32_FLOAT and DXN); a host view gives 0 and 1 there.
bool TwoComponent(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8G8_UNORM:
  case F::R8G8_SNORM:
  case F::R16G16_UNORM:
  case F::R16G16_SNORM:
  case F::R16G16_FLOAT:
  case F::R32G32_FLOAT:
  case F::BC5_UNORM:
  case F::BC5_SNORM:
    return true;
  default:
    return false;
  }
}

// The view mapping of a fetch constant swizzle: which stored component each
// shader component reads (0-3 XYZW, 4 zero, 5 one), with X and Z exchanged
// for content stored so (swap_red_blue, see Create). A one-component format
// fetches its value in every component: the game's depth restore
// (ps_beb4ddc38d3b2df5) writes the W of a depth resolve fetched with the
// identity swizzle as its depth, where a host view has 1. A two-component one
// (port 418, renut_two_component_swizzle) fetches its second in Z and W.
// x_source (port 1172): HostTexture::view_x_source, the stored component that stands for X; never with swap_red_blue.
plume::RenderComponentMapping SwizzleMapping(u32 swizzle, bool swap_red_blue,
                                             plume::RenderFormat format, uint32_t x_source = 0) {
  static std::atomic<int8_t> two_component_on_latch{0};  // port 459: latched without a guard  // port 418
  const bool two_component_on = ::rex::LatchedFlag(two_component_on_latch, [&] { return bool(REXCVAR_GET(renut_two_component_swizzle)); });
  const bool single = SingleComponent(format);
  const bool two = two_component_on && !single && TwoComponent(format);
  // Port 1436 (host code round, 2026-12-27): a table of eight entries for the four components' switches
  // (render/swizzle_mapping_rule.h, compared with them for every input by its test).
  using plume::RenderSwizzle;
  static_assert(u32(RenderSwizzle::ZERO) == 1 && u32(RenderSwizzle::ONE) == 2 && u32(RenderSwizzle::R) == 3 &&
                u32(RenderSwizzle::G) == 4 && u32(RenderSwizzle::B) == 5 && u32(RenderSwizzle::A) == 6);
  const uint32_t sources = SwizzleSources(single, two, swap_red_blue, x_source);
  return plume::RenderComponentMapping(RenderSwizzle(SwizzleSourceOf(sources, swizzle, 0)),
                                       RenderSwizzle(SwizzleSourceOf(sources, swizzle, 1)),
                                       RenderSwizzle(SwizzleSourceOf(sources, swizzle, 2)),
                                       RenderSwizzle(SwizzleSourceOf(sources, swizzle, 3)));
}

// asura-nx (v1.0.0): on deko3d, a BC1-3 texture whose colour channels are gamma (and alpha not) sampled through an
// sRGB view, the hardware's decode before filtering in place of the shader's after it (sRGB, not the Xenos
// piecewise-linear curve the shader decodes). Off: the shader's decode, as before.
REXCVAR_DEFINE_BOOL(asura_renut_hw_srgb, false, "Banjo/Renut",
                    "From asura-nx: deko3d samples BC1-BC3 textures with gamma colour signs through an sRGB view and "
                    "the shader leaves those channels alone (the sRGB curve, not the Xenos one). false: as before. "
                    "Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
plume::RenderFormat SrgbFormatFor(plume::RenderFormat f) {
  switch (f) {
  case plume::RenderFormat::BC1_UNORM:
    return plume::RenderFormat::BC1_UNORM_SRGB;
  case plume::RenderFormat::BC2_UNORM:
    return plume::RenderFormat::BC2_UNORM_SRGB;
  case plume::RenderFormat::BC3_UNORM:
    return plume::RenderFormat::BC3_UNORM_SRGB;
  default:
    return plume::RenderFormat::UNKNOWN;
  }
}

bool WantHardwareSrgb(const TextureFetch &fetch, plume::RenderFormat host_format) {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(asura_renut_hw_srgb)); });
  return on && IsDeko3D() && banjo::renut_gpu::TextureSignsOn() &&
         SrgbFormatFor(host_format) != plume::RenderFormat::UNKNOWN && fetch.Sign(0) == TextureSign::Gamma &&
         fetch.Sign(1) == TextureSign::Gamma && fetch.Sign(2) == TextureSign::Gamma &&
         fetch.Sign(3) != TextureSign::Gamma;
}

// dmc_devil-nx (e3cbf45e, DMC-15 "Hardware sRGB Texture Views (dmc_gpu_hw_srgb = true)": "BC1/BC2/BC3/RGBA8/BGRA8 sRGB
// textures decode in Maxwell texture hardware and compile as 0x8000 plain fetches", e.g. its ps_38097E59C4C17121 10,240 B /
// 56 GPR -> 3,840 B / 35 GPR): asura_renut_hw_srgb's sRGB view for 8_8_8_8 textures (host RGBA8 / BGRA8) as well, only
// those uploaded from guest memory (not a resolve's or another GPU write's: what a gamma target wrote is the Xenos
// curve's, not sRGB), not a depth words or stacked source. sRGB is not the Xenos piecewise-linear curve the shader
// decodes: a picture change, off. On its own (asura_renut_hw_srgb keeps BC1-3). false: as before.
REXCVAR_DEFINE_BOOL(dmc_renut_hw_srgb_rgba8, false, "Banjo/Renut",
                    "From dmc_devil-nx: deko3d samples RGBA8 / BGRA8 textures (uploaded, not GPU-written) with gamma "
                    "colour signs through an sRGB view and the shader leaves those channels alone (the sRGB curve, not "
                    "the Xenos one). false: as before. Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
plume::RenderFormat DmcRgba8SrgbFormat(plume::RenderFormat f) {  // UNKNOWN with the key off
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(dmc_renut_hw_srgb_rgba8)); });
  if (!on)
    return plume::RenderFormat::UNKNOWN;
  switch (f) {
  case plume::RenderFormat::R8G8B8A8_UNORM:
    return plume::RenderFormat::R8G8B8A8_UNORM_SRGB;
  case plume::RenderFormat::B8G8R8A8_UNORM:
    return plume::RenderFormat::B8G8R8A8_UNORM_SRGB;
  default:
    return plume::RenderFormat::UNKNOWN;
  }
}
bool DmcWantHardwareSrgbRgba8(const TextureFetch &fetch, const HostTexture &t, bool depth_source, bool stacked_source) {
  return IsDeko3D() && DmcRgba8SrgbFormat(t.host_format) != plume::RenderFormat::UNKNOWN && !t.gpu_written &&
         !depth_source && !stacked_source && t.texture && banjo::renut_gpu::TextureSignsOn() &&
         fetch.Sign(0) == TextureSign::Gamma && fetch.Sign(1) == TextureSign::Gamma &&
         fetch.Sign(2) == TextureSign::Gamma && fetch.Sign(3) != TextureSign::Gamma;
}

// The bindless slot of 't' seen through 'swizzle': its own view's when that is
// the swizzle it was made with, else a view made for it (kept with 't'); asura-nx: 'srgb', an sRGB view (kept
// under the swizzle with bit 12 set). With srgb false exactly as before.
// Port 1436 (host code round, 2026-12-27): the texture's own view in line; its other views and the making of one apart. What
// makes a view and its slot was written out here, in WordsViewSlot and in RawViewSlotLocked: MakeViewSlotLocked.
[[gnu::noinline, gnu::cold]] bool MakeViewSlotLocked(plume::RenderTexture *texture, const plume::RenderTextureViewDesc &desc,
                                                     std::unique_ptr<plume::RenderTextureView> &view, uint32_t &slot) {
  view = texture->createTextureView(desc);
  if (!view)
    return false;
  slot = Video::AllocateTextureSlotLocked();
  if (slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(view));
    return false;
  }
  Video::SetTextureSlotLocked(slot, texture, view.get());
  return true;
}
[[gnu::noinline]] uint32_t OtherViewSlot(HostTexture &t, u32 swizzle, bool srgb) {
  const u32 key = srgb ? ((swizzle & 0xFFFu) | 0x1000u) : swizzle;
  for (const HostTexture::SwizzleView &v : t.swizzle_views) {
    if (v.swizzle == key)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  if (srgb)  // dmc_devil-nx: an RGBA8 / BGRA8 one's with dmc_renut_hw_srgb_rgba8 (UNKNOWN otherwise)
    desc.format = DmcRgba8SrgbFormat(t.host_format) != plume::RenderFormat::UNKNOWN ? DmcRgba8SrgbFormat(t.host_format)
                                                                                     : SrgbFormatFor(t.host_format);
  desc.componentMapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format, t.view_x_source);
  HostTexture::SwizzleView v;
  v.swizzle = key;
  if (!MakeViewSlotLocked(t.texture.get(), desc, v.view, v.slot))
    return t.slot;
  NoteSlotOwner(v.slot, t, swizzle);  // tekken6-nx (2026-11-25)
  t.swizzle_views.push_back(std::move(v));
  return t.swizzle_views.back().slot;
}
[[gnu::always_inline]] inline uint32_t SlotForSwizzle(HostTexture &t, u32 swizzle, bool srgb = false) {
  return (!srgb && swizzle == t.view_swizzle) || !t.texture ? t.slot : OtherViewSlot(t, swizzle, srgb);
}

// Where a texture's guest data is depends only on the fetch constant bits in
// t.desc, so it is worked out once per texture.
// Port 1430 (host code round, 2026-12-27): once a texture, so out of line.
[[gnu::noinline, gnu::cold]] void WorkOutGuestExtent(const TextureFetch &fetch, HostTexture &t) {
  TextureGuestExtent(fetch, t.sample_pages, t.sample_sizes);
  t.sample_known = true;
}
[[gnu::always_inline]] inline void KnowGuestExtent(const TextureFetch &fetch, HostTexture &t) {
  if (!t.sample_known) [[unlikely]]
    WorkOutGuestExtent(fetch, t);
}

// pgr3-nx (2026-12-03; Admiralty Arch at a restart's
// countdown, a frame or two): the game draws a building whose texture its stream is still reading in the background
// (pgr3_io_async_min_kb); the Xbox 360's GPU reaches the draw a frame later, the read done, while the render thread
// takes it at once and read the texture before its bytes came (zeros: magenta through PGR3's colour encoding) until
// the read marked the pages and the next check uploaded it again. A read still in flight over the texture's guest
// extent is waited for first (rex/kernel/xboxkrnl/io_hooks.h; one atomic load when none is in flight, the common case;
// at most 150 ms, then as before). Before an upload reads the bytes and before a check hashes them.
// tabletennis-nx (2026-12-29): true when it waited (the read's bytes may be newer than the cards read before).
bool WaitStreamReadsLocked(HostTexture &t) {
  uint64_t waited = 0;
  for (u32 i = 0; i < 2; ++i) {
    if (t.sample_pages[i] && t.sample_sizes[i])
      waited |= rex::kernel::xboxkrnl::WaitAsyncReadsOver(t.sample_pages[i] << 12, t.sample_sizes[i], 150);
  }
  return waited != 0;
}

// The ends SampleHash reads of a region, and the spans between them: kSampleEndBytes, kSampleProbes and
// kSampleProbeBytes (render/content_check_rule.h).

// Cheap content fingerprint of a tiled texture: the first and last 256 bytes
// of the base level and of the mip chain, and spans spread through each. The
// game streams textures into memory another one used, with the same header
// (format, size, address): masks that are white at the edges (the hill's
// blend mask after the clearing's ring stencil) have the same ends, so the
// ends alone kept the old texture. Every bound texture is checked each frame
// and its guest memory is mostly out of the cache, so the cost is the lines
// read: eight spans, gathered and hashed at once. (32 spans hashed one at a
// time were a tenth of the render thread.)
uint64_t SampleHashOf(const uint32_t (&pages)[2], const uint32_t (&sizes)[2]) {
  alignas(64) uint8_t gathered[2 * (2 * kSampleEndBytes + kSampleProbes * kSampleProbeBytes)];
  uint32_t at = 0;
  for (u32 i = 0; i < 2; ++i) {
    const uint32_t page = pages[i], size = sizes[i];
    if (!page || !size)
      continue;
    const auto *data = GuestPhysicalPtr<const uint8_t>(page << 12);
    const uint32_t n = std::min<uint32_t>(size, kSampleEndBytes);
    std::memcpy(gathered + at, data, n);
    std::memcpy(gathered + at + n, data + size - n, n);
    at += 2 * n;
    if (size > 2 * n + kSampleProbeBytes) {
      const uint32_t span = size - 2 * n - kSampleProbeBytes;
      for (uint32_t p = 1; p <= kSampleProbes; ++p) {
        const uint32_t offset = n + uint32_t(uint64_t(span) * p / (kSampleProbes + 1));
        std::memcpy(gathered + at, data + offset, kSampleProbeBytes);
        at += kSampleProbeBytes;
      }
    }
  }
  return at ? banjo::renut_gpu::ContentHash64(gathered, at) : 0;  // banjo-nx: banjo_renut_pmull_hash
}
// (Port 2024: the memory's hash apart from the texture's.)
uint64_t SampleHash(const TextureFetch &fetch, HostTexture &t) {
  KnowGuestExtent(fetch, t);
  return SampleHashOf(t.sample_pages, t.sample_sizes);
}

// Fingerprint of every guest byte of a texture, for the CPU-written linear
// ones, whose writes land anywhere: N&B's font cache (FontCache.cpp,
// sub_82BEB798) inflates each new glyph into its cell of a 1920x1920 texture
// between D3DLineTexture_LockRect and D3DArrayTexture_UnlockRect.
//
// tabletennis-nx (2026-12-29, tt_texture_page_hashes): in Table Tennis' match 29 textures a frame have a page written near them (17,000
// checks in 10 s, hardly ever a changed byte), and hashing them whole was 8 % of the drawing thread. Now a hash is kept for
// each 4 KB page (render/texture_pages_rule.h; 8 bytes a page, freed with the texture) and the whole hash is the hash of
// those, everywhere: a check hashes the pages written since the last one, as pgr3_renut_page_hashes does for vertices.
REXCVAR_DEFINE_BOOL(tt_texture_page_hashes, true, "Tabletennis",
                    "A texture whose store cards show a written page hashes its written pages again (a hash per 4 KB page is "
                    "kept with it), not all of its bytes. The same uploads. Needs the store cards. false: the whole "
                    "texture, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(tt_texture_page_hashes_verify, false, "Tabletennis",
                    "tt_texture_page_hashes: every texture its pages call unchanged is hashed whole all the same; a "
                    "difference is logged and counted, and the texture goes up. A check: as slow as without")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool PageHashesOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(tt_texture_page_hashes)); });
}
bool PageHashesVerifyOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(tt_texture_page_hashes_verify)); });
}
// Since the last report: checks answered by the pages, bytes hashed for them, their textures' bytes, whole hashes taken,
// bytes hashed for those; and since the start: answers verified, wrong ones, ones a store in the meantime explains.
uint64_t g_page_hashes[5] = {}, g_page_hashes_checked[3] = {};
uint64_t TexturePageHash(uint32_t page, uint32_t from, uint32_t bytes, uint64_t seed) {
  return banjo::renut_gpu::ContentHash64(GuestPhysicalPtr<const uint8_t>(page << 12) + from, bytes, seed);
}
// tabletennis-nx (2026-12-29): what lies behind a page that is written in every frame has nothing written itself: 256 bytes are read, not
// 4096. Only where the generated tree says its marks reach no further (port 2092: cpu/card_reach.h).
REXCVAR_DEFINE_BOOL(tt_texture_page_heads, true, "Tabletennis",
                    "tt_texture_page_hashes: of a texture's page that only the page before it was written of, the first 256 bytes are "
                    "hashed: an unaligned store reaches no further. The same uploads. false: the whole page, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool PageHeadsOn() {
#if defined(RENUT_CARD_REACH_256)
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(tt_texture_page_heads)); }) && ::banjo::renut_gpu::TtAbOn(100102);
#else
  return false;
#endif
}
// tabletennis-nx (2026-12-29): in a match a check hashes 15 KB on average, and the hash waited 47 ns for each line: its own prefetches
// keep 8 lines on their way, too few for this memory with the GPU at work. A page's lines are asked for while the page before is hashed.
REXCVAR_DEFINE_BOOL(tt_texture_pages_ahead, true, "Tabletennis",
                    "tt_texture_page_hashes: the lines of a texture's written page are asked for, into the L2, before the written page in "
                    "front of it is hashed. Prefetches only. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline void AskPageLines(uint32_t page, uint32_t bytes) {
  const uint8_t *const at = GuestPhysicalPtr<const uint8_t>(page << 12);
  for (uint32_t i = 0; i < bytes; i += 64)
    __builtin_prefetch(at + i, 0, 2);
}
uint64_t g_page_hash_ticks = 0;  // the checks by pages, since the last report (19.2 MHz)
[[gnu::always_inline]] inline uint64_t PageHashTicks() {
#if defined(__SWITCH__)
  uint64_t t;
  __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t));
  return t;
#else
  return 0;
#endif
}
// The whole hash by its pages. 'all': of every page; false only when the texture's cards were read in this interval.
[[gnu::noinline]] uint64_t WholeHashByPages(HostTexture &t, bool all) {
  if (!t.page_hashes)
    t.page_hashes = std::make_unique<TexturePages>();
  TexturePages &p = *t.page_hashes;
  p.SetExtent(t.sample_pages, t.sample_sizes);
  ++g_page_hashes[3];
  return p.TakeWhole(u32(CardsInterval()), all, NextPageWritten, [](uint32_t page, uint32_t from, uint32_t bytes, uint64_t seed) {
    g_page_hashes[4] += bytes;
    return TexturePageHash(page, from, bytes, seed);
  }, [](const uint64_t *hashes, size_t bytes) { return banjo::renut_gpu::ContentHash64(hashes, bytes); });
}
// tt_texture_page_hashes_verify: 't's pages say it holds the bytes of its last whole hash. Whether it does.
[[gnu::noinline, gnu::cold]] bool PagesVerifyLocked(HostTexture &t) {
  const TexturePages before = *t.page_hashes;
  ++g_page_hashes_checked[0];
  if (WholeHashByPages(t, true) == before.whole) {
    t.page_hashes->sampled = before.sampled;
    t.page_hashes->sampled_known = before.sampled_known;
    if (!before.sampled_known || SampleHashOf(t.sample_pages, t.sample_sizes) == before.sampled)
      return true;
  }
  // (another thread may have written it since its cards were read: then they say so now)
  bool explained = true;
  size_t k = 0;
  for (u32 i = 0; i < 2; ++i) {
    for (uint32_t at = 0; t.sample_pages[i] && at < t.sample_sizes[i]; at += kTexturePageBytes, ++k)
      if (t.page_hashes->hashes[k] != before.hashes[k])
        explained &= !GuestRangeCardsClean(GuestPhysicalPtr<const u8>((t.sample_pages[i] << 12) + at), 1, CardsInterval());
  }
  const uint64_t n = ++g_page_hashes_checked[explained ? 2 : 1];
  if (!explained && (n <= 32 || (n & (n - 1)) == 0))
    RGPU_WARN("[cards] texture {:08X} (physical {:08X}, {} + {} bytes) changed in a page its cards call unwritten "
              "(tt_texture_page_hashes_verify; {} so far)",
              t.guest_va, t.sample_pages[0] << 12, t.sample_sizes[0], t.sample_sizes[1], n);
  t.page_hashes->sampled_known = false;
  return false;
}
// Whether the texture holds the bytes its kept hashes are of, by its written pages. Its cards were read in this interval.
[[gnu::noinline]] bool SameByPages(HostTexture &t) {
  TexturePages &p = *t.page_hashes;
  p.SetExtent(t.sample_pages, t.sample_sizes);
  uint64_t hashed = 0;
  static const bool ahead_on = REXCVAR_GET(tt_texture_pages_ahead);
  const bool ahead = ahead_on && ::banjo::renut_gpu::TtAbOn(100103);
  const uint64_t began = PageHashTicks();
  const bool same = p.Same(u32(CardsInterval()), PageHeadsOn(), NextPageWritten, [ahead](uint32_t page, uint32_t bytes) {
    if (ahead) [[likely]]
      AskPageLines(page, bytes);
  }, [&](uint32_t page, uint32_t from, uint32_t bytes, uint64_t seed) {
    hashed += bytes;
    return TexturePageHash(page, from, bytes, seed);
  });
  g_page_hash_ticks += PageHashTicks() - began;
  if (!same)
    return false;
  ++g_page_hashes[0];
  g_page_hashes[1] += hashed;
  g_page_hashes[2] += uint64_t(t.sample_pages[0] ? t.sample_sizes[0] : 0) + (t.sample_pages[1] ? t.sample_sizes[1] : 0);
  return !PageHashesVerifyOn() || PagesVerifyLocked(t);
}
void ReportPageHashes() {
  if (g_page_hashes[0] | g_page_hashes[3]) {
    constexpr double mb = 1.0 / 1048576.0;
    RGPU_INFO("[renut] texture page hashes (tt_texture_page_hashes), 600 frames: {} checks by their written pages ({:.1f} MB "
              "hashed of {:.1f}, {:.1f} ms), {} whole hashes taken ({:.1f} MB hashed); verified so far {}, wrong {}, written meanwhile {}",
              g_page_hashes[0], double(g_page_hashes[1]) * mb, double(g_page_hashes[2]) * mb, double(g_page_hash_ticks) / 19200.0,
              g_page_hashes[3], double(g_page_hashes[4]) * mb, g_page_hashes_checked[0], g_page_hashes_checked[1],
              g_page_hashes_checked[2]);
    // Which textures: the eight with the most pages hashed.
    std::pair<uint32_t, HostTexture *> top[8] = {};
    for (auto &[va, texture] : g_textures) {
      if (!texture || !texture->page_hashes)
        continue;
      const uint32_t pages = texture->page_hashes->looks.whole;
      if (pages > top[7].first) {
        top[7] = {pages, &*texture};
        std::sort(std::begin(top), std::end(top), [](const auto &a, const auto &b) { return a.first > b.first; });
      }
    }
    std::string line;
    for (const auto &[pages, t] : top) {
      if (!t)
        break;
      const TexturePages &p = *t->page_hashes;
      line += fmt::format("; {:08X} {}x{} at {:08X} + {} and {:08X} + {}: {} checks, {} pages of {:05X}..{:05X}, {} heads", t->guest_va, t->width,
                          t->height, p.pages[0] << 12, p.sizes[0], p.pages[1] << 12, p.sizes[1], p.looks.checks, pages, p.looks.first,
                          p.looks.last, p.looks.heads);
    }
    RGPU_INFO("[renut] the textures hashed most{}", line);
    for (auto &[va, texture] : g_textures)
      if (texture && texture->page_hashes)
        texture->page_hashes->looks = {};
  }
  std::fill(std::begin(g_page_hashes), std::end(g_page_hashes), 0);
  g_page_hash_ticks = 0;
}

uint64_t ContentHash(const TextureFetch &fetch, HostTexture &t) {
  KnowGuestExtent(fetch, t);
  if (PageHashesOn()) [[likely]]
    return WholeHashByPages(t, true);
  uint64_t hash = 0;
  for (u32 i = 0; i < 2; ++i) {
    const uint32_t page = t.sample_pages[i], size = t.sample_sizes[i];
    if (page && size)
      hash = banjo::renut_gpu::ContentHash64(GuestPhysicalPtr<const uint8_t>(page << 12), size, hash);  // banjo-nx
  }
  return hash;
}

// banjo-nx (2026-10-19, render-thread proposal 1, banjo_renut_store_cards): whether no page of the texture's guest
// extent (both ranges; their cards are read and cleared) was written since interval 'proven'.
// Port 1430 (host code round, 2026-12-27): the two ranges (the base level, the mip levels) one after the other, no loop.
// Port 1431: 'proven' as the pages' serials are, 32 bits (all ones: never proven).
[[gnu::always_inline]] inline bool ExtentClean(const HostTexture &t, uint32_t proven) {
  bool clean = proven != UINT32_MAX;
  if (t.sample_pages[0] && t.sample_sizes[0]) [[likely]]
    clean &= GuestRangeCardsClean(GuestPhysicalPtr<const u8>(t.sample_pages[0] << 12), t.sample_sizes[0], proven);
  if (t.sample_pages[1] && t.sample_sizes[1])
    clean &= GuestRangeCardsClean(GuestPhysicalPtr<const u8>(t.sample_pages[1] << 12), t.sample_sizes[1], proven);
  return clean;
}

// The bytes SampleHash reads of the texture (the store cards' report).
[[gnu::always_inline]] inline uint32_t SampledExtentBytes(const HostTexture &t) {
  return (t.sample_pages[0] ? SampleReadBytes(t.sample_sizes[0]) : 0) +
         (t.sample_pages[1] ? SampleReadBytes(t.sample_sizes[1]) : 0);
}

// Port 447 (2026-11-30): see CheckedHash.
REXCVAR_DEFINE_BOOL(renut_lock_check_kept, true, "Renut",
                    "renut_lock_whole_hash: the whole hash after a CPU lock is kept beside the sampled one, so a "
                    "texture whose bytes are as at its last lock check is not uploaded again (port 407 uploaded it "
                    "at every lock and at the next check). false: as port 407")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_lock_checks[2] = {};  // port 447: lock checks with the bytes the same / changed (render thread)

// Port 407 (renut_lock_whole_hash): the last 64 texture and surface locks' physical ranges, by serial.
struct LockRange {
  std::atomic<uint32_t> first{0}, end{0};  // physical bytes [first, end)
  std::atomic<uint32_t> resource{0};       // the locked resource (its unlock notes the range again)
  std::atomic<uint32_t> read_only{0};      // port 1078: a lock to read only (the checks below take it as any other)
  std::atomic<uint64_t> serial{0};
};
LockRange g_lock_ranges[64];
std::atomic<uint64_t> g_lock_serial{0};
// pgr4-nx (2026-12-08): see LockedSinceCheck.
REXCVAR_DEFINE_BOOL(renut_lock_scan_since, true, "Renut",
                    "Renut's renderer: a texture's content check looks only at the lock ring's slots of the locks made "
                    "since its last check, not all 64. Exact. In-run A/B 512")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool LockScanSinceOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_lock_scan_since)); });
  return on && banjo::renut_gpu::g_ab_off_plain != 512;
}

// Port 407: whether a lock since the texture's last check overlapped its guest extent; takes the current serial. A
// lock more than 64 locks old is not seen (the ring is that long): its texture was checked since, or the sampled hash
// decides as before.
// Port 1430 (host code round, 2026-12-27): whether anything was locked since is asked in line, the ring is read out of line,
// and its whole scan (A/B 512's other half) apart from the short one; the texture's two ranges are worked out once, not
// at every slot (a range of no bytes is one nothing meets: its end is its start).
struct ExtentBytes {
  uint32_t a0, e0, a1, e1;
  explicit ExtentBytes(const HostTexture &t)
      : a0(t.sample_pages[0] << 12), e0(a0 + t.sample_sizes[0]), a1(t.sample_pages[1] << 12), e1(a1 + t.sample_sizes[1]) {}
  bool Meets(const LockRange &r) const {
    const uint32_t first = r.first.load(std::memory_order_relaxed), end = r.end.load(std::memory_order_relaxed);
    return (a0 != e0 && a0 < end && first < e0) || (a1 != e1 && a1 < end && first < e1);
  }
};
[[gnu::noinline, gnu::cold]] bool LockedSinceWhole(const ExtentBytes &extent, uint64_t seen, uint64_t now) {
  for (const LockRange &r : g_lock_ranges) {
    const uint64_t serial = r.serial.load(std::memory_order_acquire);
    if (serial > seen && serial <= now && extent.Meets(r))
      return true;
  }
  return false;
}
[[gnu::noinline]] bool LockedSinceScan(HostTexture &t, uint64_t now) {
  const uint64_t seen = now - (uint32_t(now) - t.lock_seen);  // port 1431: the serial's low word is kept
  t.lock_seen = uint32_t(now);
  const ExtentBytes extent(t);
  // pgr4-nx (2026-12-08, the 16.5 ms goal; renut_lock_scan_since, A/B 512): only the slots of the serials since 'seen'
  // (serial s is in slot s & 63; a slot holding another serial, or 0 while it is written, is one the whole scan skips
  // too): a texture's first check after any lock read all 64 slots' atomics, at every texture's first check of a frame
  // the game locked anything in. The same ranges are tested.
  if (!LockScanSinceOn()) [[unlikely]]
    return LockedSinceWhole(extent, seen, now);
  for (uint64_t s = std::max<uint64_t>(seen, now >= 64 ? now - 64 : 0) + 1; s <= now; ++s) {
    const LockRange &r = g_lock_ranges[s & 63];
    if (r.serial.load(std::memory_order_acquire) == s && extent.Meets(r))
      return true;
  }
  return false;
}
// The serial before the key: with renut_lock_whole_hash off nothing is noted, so it never moves (NoteTextureLock).
[[gnu::always_inline]] inline bool LockedSinceCheck(HostTexture &t) {
  const uint64_t now = g_lock_serial.load(std::memory_order_acquire);
  return uint32_t(now) != t.lock_seen && LockWholeHash() && LockedSinceScan(t, now);
}

// Port 529 (mw3-nx v1.0.1, its BUG-019A; hardened): a single-level 3D texture the CPU writes (not a resolve's) is hashed
// whole. SampleHash reads its ends and eight 1 KB probes; Modern Warfare 3 rewrites its $model_lighting volume (512x256x4,
// 2 MB) in places between them, so the old lighting stayed (black or flickering characters). Exact: the whole hash only
// sees more changes. Its cost is a 3D texture's whole bytes when its cards (or no cards) say it may have changed.
REXCVAR_DEFINE_BOOL(mw3_texture_3d_whole_hash, true, "Renut",
                    "A single-level 3D texture the CPU writes is hashed whole, not by its sampled ends and probes "
                    "(which missed Modern Warfare 3's lighting volume updates: black characters). false: sampled, as "
                    "before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(mw3_untile_fused, true, "Renut",
                    "A 2D tiled texture level kept as it is (8in32 4-byte or 8in16 8/16-byte blocks) is untiled and "
                    "byte-swapped into the upload in one pass (port 530, from mw3-nx; the same bytes). false: copied in "
                    "runs, then swapped, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1265 (MPayne3-nx, maafeu, 2026-12-26): see render/untile_tiles.h.
REXCVAR_DEFINE_BOOL(renut_untile_tiles, true, "Renut",
                    "A 2D tiled texture level kept as it is (4, 8 or 16-byte blocks) is untiled tile by tile in the order it "
                    "lies in memory, not along the picture's rows, and a linear one's rows are copied with their lines asked "
                    "for ahead (timing only: the same bytes; deko3d only, whose staging memory is cached). false: along the "
                    "rows, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1094 (tekken6-nx's tekken_texture_whole_hash and nfsmw-nx, 2026-12-26; reworked: render/texture_whole_rule.h).
REXCVAR_DEFINE_BOOL(renut_cards_whole_texture_hash, true, "Renut",
                    "With the store cards on, a tiled texture whose memory was written and whose sampled hash is still "
                    "the same is hashed whole, all its levels (Need for Speed: Most Wanted kept the last course's track "
                    "map: two textures alike where the samples read). Exact: more changes are seen. false: the samples "
                    "alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_cards_whole[2] = {};  // port 1094: whole hashes taken, uploads they asked for (render thread)

// Whether a texture's check hashes it whole although its caller asked for the sampled hash (port 529).
// Port 1430: the dimension first (nearly every texture is no volume), the key last.
[[gnu::always_inline]] inline bool WholeHash3D(const TextureFetch &fetch, const HostTexture &t) {
  if (fetch.Dimension() != TextureDimension::Tex3D || t.gpu_written || t.mip_levels != 1) [[likely]]
    return false;
  static std::atomic<int8_t> on_slot{0};  // port 1178
  return ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(mw3_texture_3d_whole_hash)); });
}

// Port 1430 (host code round, 2026-12-27): CheckedHash's ways apart. The one that runs at every texture's first use in a
// frame (no lock since, the cards prove the bytes) is CheckedHash itself: the cards' reads, the interval, the last hash. The
// bytes hashed again, the check after a lock, the cards' verify and the log lines are functions of their own, in the same
// order of effects.
[[gnu::noinline, gnu::cold]] void LogLockChecks() {
  RGPU_INFO("[renut] texture checks after a CPU lock (renut_lock_whole_hash): {} with the bytes as at the last "
            "one (no upload asked), {} changed or first (uploaded)", g_lock_checks[0], g_lock_checks[1]);
}
[[gnu::noinline, gnu::cold]] void LogWholeHashUpload(const HostTexture &t, uint64_t n) {
  RGPU_INFO("[renut] texture {:08X} ({}x{}) written where the samples do not read: uploaded ({} so far, {} whole "
            "hashes; renut_cards_whole_texture_hash)", t.guest_va, t.width, t.height, n, g_cards_whole[0]);
}
// The cards prove the bytes, and banjo_renut_store_cards_verify hashes them all the same.
[[gnu::noinline, gnu::cold]] bool CardsVerifyDiffers(const TextureFetch &fetch, HostTexture &t, bool sampled, uint64_t bytes) {
  const uint64_t hash = sampled ? SampleHash(fetch, t) : ContentHash(fetch, t);
  if (hash == t.last_hash)
    return false;
  static uint32_t logged = 0;
  if (logged++ < 32)
    RGPU_WARN("[cards] texture {:08X} (physical {:08X}, {} bytes) changed under clean cards: a writer of guest "
              "memory that marks none (banjo_renut_store_cards_verify)",
              t.guest_va, t.sample_pages[0] << 12, bytes);
  banjo::renut_gpu::CountTextureCards(bytes, 3);
  t.last_hash = hash;
  return true;
}

// The bytes may have changed: they are hashed (its cards, if any, are read already).
[[gnu::noinline]] uint64_t HashAgain(const TextureFetch &fetch, HostTexture &t, bool sampled, bool cards) {
  const bool waited = WaitStreamReadsLocked(t);  // pgr3-nx (2026-12-03): a stream read still writing it
  // tabletennis-nx (2026-12-29, tt_texture_page_hashes): the pages written since its hashes were taken are hashed first. All
  // the same: both hashes are the ones kept. (A read waited for marked its pages after their cards were read: all of them.)
  const bool by_pages = cards && !waited && PageHashesOn();
  // (In-run A/B 100101: its off half hashes every page, the bytes hashed without the key. The hash itself stays the pages': another one
  // would send every texture up again at each change of halves.)
  const bool written_only = ::banjo::renut_gpu::TtAbOn(100101);
  const bool same = by_pages && written_only && t.page_hashes && SameByPages(t);
  const auto whole = [&] {
    return same ? t.page_hashes->whole : by_pages ? WholeHashByPages(t, !written_only) : ContentHash(fetch, t);
  };
  uint64_t hash;
  if (!sampled) {
    hash = whole();
  } else if (same && t.page_hashes->sampled_known) {
    hash = t.page_hashes->sampled;
  } else {
    hash = SampleHash(fetch, t);
    if (same) {
      t.page_hashes->sampled = hash;
      t.page_hashes->sampled_known = true;
    }
  }
  static const bool cards_whole = REXCVAR_GET(renut_cards_whole_texture_hash);
  if (cards && sampled && cards_whole && !t.gpu_written) {  // port 1094: a page of it was written since its last check
    const uint64_t kept = t.content_hash;
    hash = WholeCheckedHash(hash, t.uploaded, t.content_hash, t.lock_whole_hash, t.lock_whole_known, [&] {
      ++g_cards_whole[0];
      return whole();
    });
    if (t.content_hash != kept) {
      const uint64_t n = ++g_cards_whole[1];
      if ((n & (n - 1)) == 0) [[unlikely]]
        LogWholeHashUpload(t, n);
    }
  }
  t.last_hash = hash;
  t.hash_interval = cards ? u32(CardsInterval()) : UINT32_MAX;
  if (cards)
    banjo::renut_gpu::CountTextureCards(0, 1);
  return hash;
}

// Port 407: a CPU lock wrote it: the whole hash.
// Port 447 (2026-11-30): port 407 returned the whole hash here, which
// the callers compare with the sampled hash they keep (content_hash): never equal, so every lock uploaded the
// texture, changed or not, and the next check (a sampled hash against the whole one now kept) uploaded it again.
// Now the whole hash is kept beside it (lock_whole_hash): the bytes the same as at the last lock check, nothing
// more is uploaded than the sampled hash asks for; else the callers are made to upload (content_hash moved off the
// sampled hash returned). The sampled hash stays what the callers keep. renut_lock_check_kept off: as port 407.
[[gnu::noinline]] uint64_t HashAfterLock(const TextureFetch &fetch, HostTexture &t, bool cards) {
  static std::atomic<int8_t> kept_latch{0};  // port 459: latched without a guard
  if (!::rex::LatchedFlag(kept_latch, [] { return bool(REXCVAR_GET(renut_lock_check_kept)); })) [[unlikely]] {
    if (cards)
      ExtentClean(t, UINT32_MAX);  // its cards are read and cleared: no card proof for this check
    return HashAgain(fetch, t, false, cards);
  }
  const uint64_t whole = ContentHash(fetch, t);
  const uint64_t hash = SampleHash(fetch, t);
  if (whole != t.lock_whole_hash || !t.lock_whole_known) {
    if (t.uploaded && hash == t.content_hash)
      t.content_hash = hash + 1;  // changed where the samples do not read: the callers upload it
    ++g_lock_checks[1];
  } else {
    ++g_lock_checks[0];
  }
  t.lock_whole_hash = whole;
  t.lock_whole_known = true;
  t.last_hash = hash;
  t.hash_interval = cards ? u32(CardsInterval()) : UINT32_MAX;
  const uint64_t n = g_lock_checks[0] + g_lock_checks[1];
  if ((n & (n - 1)) == 0 || (n & 0xFFFu) == 0) [[unlikely]]
    LogLockChecks();
  return hash;
}

// The content check's hash (SampleHash of a tiled texture, ContentHash of a linear one), or the last one taken when
// the cards prove the bytes unchanged since: then the bytes are those hashed, and so would the hash be.
uint64_t CheckedHash(const TextureFetch &fetch, HostTexture &t, bool sampled) {
  KnowGuestExtent(fetch, t);
  if (sampled && WholeHash3D(fetch, t)) [[unlikely]]
    sampled = false;  // port 529: the whole extent, as a linear texture's (the lock path has nothing to add)
  const bool cards = banjo::renut_gpu::StoreCardsOn();
  if (sampled && LockedSinceCheck(t)) [[unlikely]]
    return HashAfterLock(fetch, t, cards);
  if (!cards || !ExtentClean(t, t.hash_interval)) [[unlikely]]
    return HashAgain(fetch, t, sampled, cards);
  t.hash_interval = u32(CardsInterval());
  // The bytes the hash would have read: all of a linear texture; SampleHash's ends and spans of a tiled one.
  const uint64_t bytes = sampled ? SampledExtentBytes(t)
                                 : uint64_t(t.sample_pages[0] ? t.sample_sizes[0] : 0) +
                                       (t.sample_pages[1] ? t.sample_sizes[1] : 0);
  if (banjo::renut_gpu::StoreCardsVerifyOn() && CardsVerifyDiffers(fetch, t, sampled, bytes)) [[unlikely]]
    return t.last_hash;
  g_refresh_kind = 2;  // pgr4-nx (renut_steady_census): proven by the cards
  banjo::renut_gpu::CountTextureCards(bytes, 0);
  return t.last_hash;
}

struct LevelSource {
  const uint8_t *base = nullptr;  // start of the level's storage (or its packed tail)
  uint32_t pitch_blocks = 0;      // blocks per row of the storage
  uint32_t height_blocks = 0;     // rows of blocks per depth slice (3D)
  uint32_t x_blocks = 0, y_blocks = 0, z_offset = 0;  // offset inside a packed tail
};

// Port 1265 (MPayne3-nx, maafeu, 2026-12-26; render/untile_tiles.h): on deko3d only. Elsewhere the staging may be
// write-combined memory, which wants whole rows.
bool UntileTilesOn() {
  static const bool on = REXCVAR_GET(renut_untile_tiles) && IsDeko3D();
  return on;
}

// The level's whole tiles are copied tile by tile.
bool UntileByTiles(const TextureFormatInfo &info, const TextureFetch &fetch, const LevelSource &src, uint32_t blocks_w,
                   uint32_t blocks_h, uint32_t depth) {
  return UntileTilesOn() && fetch.Tiled() && fetch.Dimension() != TextureDimension::Tex3D && depth == 1 &&
         src.z_offset == 0 && info.conversion == TexelConversion::Copy && info.host_block_bytes == info.guest_block_bytes &&
         std::has_single_bit(uint32_t(info.guest_block_bytes)) &&
         UntileTilesFit(uint32_t(std::countr_zero(info.guest_block_bytes)), src.x_blocks, src.y_blocks, blocks_w, blocks_h);
}

// Untiles/copies one subresource (level, slice) into 'dst' rows of host blocks.
// Tiled rows are copied a run of blocks at a time where the tiling keeps
// them together, as the game's UntileSurface does.
// (port 1437: one copy; it was written out in itself twice for what is no whole tile, and once more for the rows' caller)
[[gnu::noinline, gnu::noclone]]
void ReadLevel(const TextureFormatInfo &info, const TextureFetch &fetch, const LevelSource &src,
               uint32_t blocks_w, uint32_t blocks_h, uint32_t depth, uint8_t *dst,
               uint32_t dst_row_pitch, uint32_t dst_slice_pitch) {
  const uint32_t gbpb = info.guest_block_bytes;
  const uint32_t hbpb = info.host_block_bytes;
  const uint32_t bpb_log2 = uint32_t(std::countr_zero(gbpb));
  const u32 endian = fetch.Endian();
  const bool is_3d = fetch.Dimension() == TextureDimension::Tex3D;
  const uint32_t run = is_3d ? 1 : TiledRunBlocks(bpb_log2);

  if (UntileByTiles(info, fetch, src, blocks_w, blocks_h, depth)) {  // port 1265: what is no whole tile, as below
    const uint32_t whole_w = blocks_w & ~(kTileBlocks - 1), whole_h = blocks_h & ~(kTileBlocks - 1);
    for (uint32_t y = 0; y < whole_h; y += kTileBlocks)
      UntileTileRow(src.base + TileOffset(src.pitch_blocks, src.x_blocks, src.y_blocks + y, bpb_log2), whole_w / kTileBlocks,
                    bpb_log2, endian, dst + size_t(y) * dst_row_pitch, dst_row_pitch);
    LevelSource rest = src;
    if (whole_w < blocks_w) {
      rest.x_blocks += whole_w;
      ReadLevel(info, fetch, rest, blocks_w - whole_w, whole_h, 1, dst + size_t(whole_w) * gbpb, dst_row_pitch,
                dst_slice_pitch);
    }
    if (whole_h < blocks_h) {
      rest.x_blocks = src.x_blocks;
      rest.y_blocks += whole_h;
      ReadLevel(info, fetch, rest, blocks_w, blocks_h - whole_h, 1, dst + size_t(whole_h) * dst_row_pitch, dst_row_pitch,
                dst_slice_pitch);
    }
    return;
  }

  // Port 164 (from fnxf_xiii, its note of 2026-11-06): blocks kept as they are are gathered straight into the
  // staging row and swapped there (no row buffer, no second copy); the others through a per-thread row buffer (no
  // allocation per level). The same bytes in the same places.
  // Port 395 (Gears-NX, 2026-11-20; renut_vulkan_upload_rows): not on Vulkan. The swap in place reads the staging row
  // back, and there the upload ring is write-combined host memory (device-local through the BAR on a GTX 1080): a
  // 1024x1024 DXT1 level took 41 ms, a 2048x1024 DXT5 with its levels 142 ms, on the render thread. Through the row
  // buffer the staging is only written. deko3d's staging is CPU-cached: the Switch is unchanged.
  // Port 530 (mw3-nx v1.0.1, its Round 8; render/untile_row.h): a 2D tiled level whose blocks are kept as they are,
  // with the swaps 8in32 (4-byte blocks) or 8in16 (8 / 16-byte), untiled and swapped into the staging row in one pass.
  // The same bytes (tools/tests/untile_row_test.cpp). It only writes the staging, so Vulkan's rule below (no reads of it)
  // holds. mw3_untile_fused off: the runs and the swap pass below, as before.
  static std::atomic<int8_t> fused_on_slot{0};  // port 1178
  const bool fused_on = ::rex::LatchedFlag(fused_on_slot, [] { return bool(REXCVAR_GET(mw3_untile_fused)); });
  if (fused_on && fetch.Tiled() && !is_3d && depth == 1 && src.z_offset == 0 &&
      info.conversion == TexelConversion::Copy && hbpb == gbpb && UntileRowFits(gbpb, endian, src.x_blocks)) {
    for (uint32_t y = 0; y < blocks_h; ++y)
      UntileSwapRow2D(src.base, src.pitch_blocks, src.x_blocks, y + src.y_blocks, gbpb, bpb_log2, endian, blocks_w,
                      dst + size_t(y) * dst_row_pitch);
    return;
  }
  static std::atomic<int8_t> staging_readable_slot{0};  // port 1178
  const bool staging_readable =
      ::rex::LatchedFlag(staging_readable_slot, [] { return !(IsVulkan() && REXCVAR_GET(renut_vulkan_upload_rows)); });
  const bool direct = staging_readable && info.conversion == TexelConversion::Copy && hbpb == gbpb;
  thread_local std::vector<uint8_t> t_row;
  const size_t row_size = size_t(blocks_w) * gbpb;
  if (!direct && t_row.size() < row_size)
    t_row.resize(row_size);
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < blocks_h; ++y) {
      const uint32_t sy = y + src.y_blocks;
      const uint32_t sz = z + src.z_offset;
      uint8_t *out = dst + size_t(z) * dst_slice_pitch + size_t(y) * dst_row_pitch;
      uint8_t *row = direct ? out : t_row.data();
      if (fetch.Tiled()) {
        for (uint32_t x = 0; x < blocks_w;) {
          const uint32_t sx = x + src.x_blocks;
          const uint32_t offset =
              is_3d ? TiledOffset3D(sx, sy, sz, src.pitch_blocks, src.height_blocks, bpb_log2)
                    : TiledOffset2D(sx, sy, src.pitch_blocks, bpb_log2);
          const uint32_t count = std::min(run - sx % run, blocks_w - x);
          std::memcpy(row + size_t(x) * gbpb, src.base + offset, size_t(count) * gbpb);
          x += count;
        }
      } else {
        const size_t offset = (size_t(sz) * src.height_blocks + sy) * src.pitch_blocks * gbpb +
                              size_t(src.x_blocks) * gbpb;
        if (UntileTilesOn())
          CopyRowAhead(row, src.base + offset, row_size);  // port 1265
        else
          std::memcpy(row, src.base + offset, row_size);
      }
      SwapEndian(endian, row, row, row_size);
      if (direct)
        continue;
      if (info.conversion == TexelConversion::Copy)
        std::memcpy(out, row, size_t(blocks_w) * hbpb);
      else if (info.decoded_blocks)
        DecodeBlockRow(info.conversion, row, out, blocks_w, dst_row_pitch / info.block_size);
      else
        ConvertTexels(info.conversion, row, out, blocks_w);
    }
  }
}


// Port 171 (from fnxf_xiii, its notes of 2026-10-28 and 11-05; banjo_renut_untile_helpers): a large level untiled by
// the render thread and two helpers (cores 0 and 2, the render thread's priority), in twelve bands taken in turn.
// fnxf_xiii's area loads: uploads of 124-311 ms a frame, nearly all of it ReadLevel (a 4096x4096 DXT1 level 38 ms,
// 2048x2048 ones 12-17 ms), while the game waited. A band reads guest memory and writes its own rows of the staging
// buffer: the same bytes in the same places. A helper may join late or not at all: the render thread's part takes
// whatever the helpers did not, and only the helpers that joined are waited for.
class UntileHelpers {
public:
  static constexpr u32 kParts = 3;  // the render thread is part 0

  void Run(const std::function<void(u32)> &fn) {
    Start();
    {
      std::lock_guard lock(mutex_);
      fn_ = &fn;
      busy_ = 0;
      active_ = true;
      ++generation_;
    }
    wake_.notify_all();
    fn(0);
    std::unique_lock lock(mutex_);
    active_ = false;
    done_.wait(lock, [this] { return busy_ == 0; });
    fn_ = nullptr;
  }

  void Loop(u32 index) {
    banjo::renut_gpu::OnCopyHelperStart(index);
    uint64_t seen = 0;
    for (;;) {
      const std::function<void(u32)> *fn;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return generation_ != seen; });
        seen = generation_;
        if (!active_)
          continue;  // that run is over
        fn = fn_;
        ++busy_;
      }
      (*fn)(index + 1);
      {
        std::lock_guard lock(mutex_);
        --busy_;
      }
      done_.notify_one();
    }
  }

private:
  void Start();
  bool started_ = false;
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  uint64_t generation_ = 0;
  u32 busy_ = 0;         // helpers inside the current run's fn
  bool active_ = false;  // a run is taking helpers
  const std::function<void(u32)> *fn_ = nullptr;
};
UntileHelpers g_untile_helpers;

void UntileHelpers::Start() {
  if (started_)
    return;
  started_ = true;
  banjo::renut_gpu::StartLongLivedThread([] { g_untile_helpers.Loop(0); }, 64 << 10);
  banjo::renut_gpu::StartLongLivedThread([] { g_untile_helpers.Loop(1); }, 64 << 10);
}

// A level split in bands: 256 KB of guest blocks or more, one slice, 48 rows of blocks at least.
bool LevelIsLarge(const TextureFormatInfo &info, uint32_t blocks_w, uint32_t blocks_h, uint32_t depth) {
  return depth == 1 && blocks_h >= 3 * 16 && uint64_t(blocks_w) * blocks_h * info.guest_block_bytes >= (256u << 10);
}

void ReadLevelParallel(const TextureFormatInfo &info, const TextureFetch &fetch, const LevelSource &src,
                       uint32_t blocks_w, uint32_t blocks_h, uint32_t depth, uint8_t *dst, uint32_t dst_row_pitch,
                       uint32_t dst_slice_pitch) {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_renut_untile_helpers)); });
  if (!on || !LevelIsLarge(info, blocks_w, blocks_h, depth)) {
    ReadLevel(info, fetch, src, blocks_w, blocks_h, depth, dst, dst_row_pitch, dst_slice_pitch);
    return;
  }
  // Port 1265: a band of a level copied tile by tile is whole rows of tiles (the last one with what is left).
  const bool by_tiles = UntileByTiles(info, fetch, src, blocks_w, blocks_h, depth);
  const u32 unit = by_tiles ? kTileBlocks : 1, units = blocks_h / unit;
  const u32 kBands = 4 * UntileHelpers::kParts;
  std::atomic<u32> next{0};
  const std::function<void(u32)> part = [&](u32) {
    for (u32 k; (k = next.fetch_add(1, std::memory_order_relaxed)) < kBands;) {
      const uint32_t y0 = units * k / kBands * unit, y1 = k + 1 == kBands ? blocks_h : units * (k + 1) / kBands * unit;
      if (y1 <= y0)
        continue;
      LevelSource band = src;
      band.y_blocks += y0;
      ReadLevel(info, fetch, band, blocks_w, y1 - y0, 1, dst + size_t(y0) * dst_row_pitch, dst_row_pitch,
                dst_slice_pitch);
    }
  };
  g_untile_helpers.Run(part);
}
// Port 1187 (mf2_nx, MasaGratoR; renut_gpu_untile): guest bytes copied as they are, large ones by the render thread and
// the untile's helpers in bands.
void CopyGuestBytes(uint8_t *dst, const uint8_t *src, uint64_t bytes) {
  static std::atomic<int8_t> on_slot{0};
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_renut_untile_helpers)); });
  if (!on || bytes < (512u << 10)) {
    std::memcpy(dst, src, size_t(bytes));
    return;
  }
  constexpr uint64_t kBand = 128u << 10;
  std::atomic<uint64_t> next{0};
  const std::function<void(u32)> part = [&](u32) {
    for (uint64_t at; (at = next.fetch_add(kBand, std::memory_order_relaxed)) < bytes;)
      std::memcpy(dst + at, src + at, size_t(std::min(kBand, bytes - at)));
  };
  g_untile_helpers.Run(part);
}

// A level of a texture whose rows the GPU untiled: where they are.
struct GpuUntiledLevel {
  uint32_t level, slice;
  plume::RenderBufferReference rows;
};
constexpr uint32_t kGpuUntiledMax = 24;  // six faces of four large levels; the rest by the CPU

// The texture's large tiled levels through render/gpu_untile.cpp, all dispatched before one wait: into 'out', their count.
// The guest bytes are read here, as Upload would read them. A level not in 'out' is the CPU's, as before.
uint32_t UntileOnGpuLocked(const HostTexture &t, const TextureFetch &fetch, uint32_t slices, GpuUntiledLevel *out) {
  struct Job {
    GpuUntileLevel blocks;
    uint32_t row_pitch;
    UploadAllocation raw;
    std::vector<uint8_t> expected;
  };
  Job jobs[kGpuUntiledMax];
  uint32_t count = 0;
  u32 block_width, block_height;
  FormatBlockSize(fetch.Format(), block_width, block_height);
  const uint32_t bs = t.info.block_size, bytes = t.info.guest_block_bytes;
  auto &s = State();
  const bool verify = GpuUntileVerifyOn();
  for (uint32_t level = 0; level < t.mip_levels && count < kGpuUntiledMax; ++level) {
    const uint32_t w = std::max(1u, t.width >> level), h = std::max(1u, t.height >> level);
    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    if (!layout.page)
      continue;
    GpuUntileLevel l;
    l.pitch_blocks = layout.pitch_texels / block_width;
    l.x_blocks = layout.tail_x_blocks;
    l.y_blocks = layout.tail_y_blocks;
    l.blocks_w = (w + bs - 1) / bs;
    l.blocks_h = (h + bs - 1) / bs;
    l.log2_block_bytes = uint32_t(std::countr_zero(bytes));
    if (layout.tail_z || !GpuUntileFits(l))
      break;  // (the levels after it are smaller still)
    const uint64_t extent = GpuUntileExtent(l, [](u32 x, u32 y, u32 pitch, u32 log2) { return TiledOffset2D(x, y, pitch, log2); });
    const uint32_t row_pitch = (l.blocks_w * bytes + 255u) & ~255u;
    for (uint32_t slice = 0; slice < slices && count < kGpuUntiledMax; ++slice) {
      const uint8_t *guest = GuestPhysicalPtr<const uint8_t>((layout.page << 12) + layout.offset +
                                                             std::min(slice, t.depth - 1) * layout.slice_bytes);
      plume::RenderBufferReference rows;
      if (!guest || !GpuUntileRoomLocked(uint64_t(row_pitch) * l.blocks_h, rows))
        continue;
      Job &job = jobs[count];
      job.raw = s.uploads[s.frame].Allocate(extent, 512);
      if (!job.raw)
        return 0;  // (no upload memory: Upload says so itself; nothing was dispatched)
      const auto start = std::chrono::steady_clock::now();
      CopyGuestBytes(static_cast<uint8_t *>(job.raw.cpu), guest, extent);
      GpuUntileCountLocked(extent, uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                std::chrono::steady_clock::now() - start).count()));
      if (verify) {
        LevelSource src;
        src.base = guest;
        src.pitch_blocks = l.pitch_blocks;
        src.height_blocks = layout.height / block_height;
        src.x_blocks = l.x_blocks;
        src.y_blocks = l.y_blocks;
        src.z_offset = 0;
        job.expected.resize(size_t(row_pitch) * l.blocks_h);
        ReadLevel(t.info, fetch, src, l.blocks_w, l.blocks_h, 1, job.expected.data(), row_pitch, row_pitch * l.blocks_h);
      }
      job.blocks = l;
      job.row_pitch = row_pitch;
      out[count++] = {level, slice, rows};
    }
  }
  if (!count)
    return 0;
  GpuUntileBeginLocked();
  uint32_t done = 0;
  for (; done < count; ++done)
    if (!GpuUntileDispatchLocked(jobs[done].blocks, fetch.Endian(), jobs[done].row_pitch, jobs[done].raw.ref, out[done].rows))
      break;
  GpuUntileEndLocked();
  if (verify)
    for (uint32_t i = 0; i < done; ++i)
      GpuUntileCheckLocked(out[i].rows, jobs[i].row_pitch, jobs[i].blocks.blocks_w * bytes, jobs[i].blocks.blocks_h,
                           std::move(jobs[i].expected));
  return done;
}

// Staging data read from guest memory at submission rather than at the draw,
// the way the GPU reads a texture when it executes (see BindTextureLocked).
struct PendingFill {
  TextureFormatInfo info;
  TextureFetch fetch;
  LevelSource src;
  uint32_t blocks_w, blocks_h, depth;
  uint8_t *dst;
  uint32_t row_pitch, slice_pitch;
};
std::vector<PendingFill> g_pending_fills;  // (added to by PendTextureFill alone: g_pass_state.texture_fills says whether there are any)
static void PendTextureFill(const PendingFill &fill) {
  g_pending_fills.push_back(fill);
  g_pass_state.texture_fills = true;
}

// dishonored-nx (2026-10-31, dishonored_renut_zero_level_recheck; port 104): whether a level's guest bytes (at most the
// first 64 KB) are all zero: a level the game has not streamed in yet (a zero DXT block is black).
static bool GuestLevelZero(const uint8_t *p, size_t bytes) {
  if (!p || !bytes)
    return false;
  bytes = std::min<size_t>(bytes, 64 * 1024);
  size_t i = 0;
  for (; i + 8 <= bytes; i += 8) {
    uint64_t w;
    std::memcpy(&w, p + i, 8);
    if (w)
      return false;
  }
  for (; i < bytes; ++i)
    if (p[i])
      return false;
  return true;
}
// Its counts, logged every 600 frames while a texture is watched.
uint64_t g_zero_rechecks = 0, g_zero_reuploads = 0, g_zero_marked = 0;

// Port 1547 (renut_alpha_proof): how the alpha of an uploaded texture's texels is read from its rows; kNone: not read. A texture
// uploaded again and again (kAlphaScans times) is read no more.
constexpr uint8_t kAlphaScans = 8;
AlphaStore AlphaStoreOf(HostTexture &t, const TextureFetch &fetch) {
  if (!AlphaProofWanted() || t.alpha_scans >= kAlphaScans || fetch.Dimension() != TextureDimension::Tex2D ||
      t.dimension != TextureDimension::Tex2D || t.stacked || t.depth != 1 || t.info.decoded_blocks)
    return AlphaStore::kNone;
  switch (t.info.host) {
  case plume::RenderFormat::BC1_UNORM: return t.info.host_block_bytes == 8 ? AlphaStore::kBc1 : AlphaStore::kNone;
  case plume::RenderFormat::BC2_UNORM: return t.info.host_block_bytes == 16 ? AlphaStore::kBc2 : AlphaStore::kNone;
  case plume::RenderFormat::BC3_UNORM: return t.info.host_block_bytes == 16 ? AlphaStore::kBc3 : AlphaStore::kNone;
  case plume::RenderFormat::R8G8B8A8_UNORM:
  case plume::RenderFormat::B8G8R8A8_UNORM: return t.info.host_block_bytes == 4 ? AlphaStore::kLast8 : AlphaStore::kNone;
  default: return AlphaStore::kNone;
  }
}

// Records the copies of every level into 't'. The guest data is read now, or
// when the command list is submitted if 'defer_read'.
bool Upload(HostTexture &t, const TextureFetch &fetch, bool defer_read) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kUpload);  // blur-nx (2026-11-17)
  KnowGuestExtent(fetch, t);
  t.alpha_known = false;  // port 1547
  WaitStreamReadsLocked(t);  // pgr3-nx (2026-12-03): the bytes a stream read is still writing come first
  // blur-nx (2026-11-18, the census's #7 and #24): which textures upload again, and how much.
  if (::renut::gpu::host_batch::CensusOn()) {
    const uint64_t bytes = uint64_t(t.width) * t.height * 4;  // (a size's measure: four bytes a texel)
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kUploadCalls);
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kUploadBytes, bytes);
    ::renut::gpu::host_batch::NoteUpload(t.guest_va, t.width, t.height, uint32_t(t.guest_format), bytes);
  }
  FlushResolveMipsLocked(t);  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips): from the level 0 the resolves left
  // banjo-nx (2026-10-19, render-thread proposal 1): the interval the guest bytes are read in: now, or at the next
  // kick's flush (FlushTextureFillsLocked, right after FlushVertexFillsLocked starts a new interval; a later one is
  // only more cautious).
  t.read_interval = CardsInterval() + (defer_read ? 1 : 0);
  // banjo-nx (2026-10-19, render-thread proposal 3): no g_texture_epoch bump: an upload changes content, not a binding.
  t.resolve_signature = 0;  // banjo-nx (banjo_renut_resolve_skip): not what a resolve left any more
  u32 block_width, block_height;
  FormatBlockSize(fetch.Format(), block_width, block_height);

  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  // Port 1187 (renut_gpu_untile, off): the large levels of a tiled 2D or cube texture whose blocks are kept as they are.
  GpuUntiledLevel gpu_levels[kGpuUntiledMax];
  uint32_t gpu_level_count = 0;
  if (!defer_read && GpuUntileOnLocked() && fetch.Tiled() && !fetch.Stacked() && !t.stacked &&
      (fetch.Dimension() == TextureDimension::Tex2D || fetch.Dimension() == TextureDimension::Cube) &&
      t.info.conversion == TexelConversion::Copy && !t.info.decoded_blocks &&
      t.info.host_block_bytes == t.info.guest_block_bytes && std::has_single_bit(t.info.guest_block_bytes)) [[unlikely]]
    gpu_level_count = UntileOnGpuLocked(t, fetch, t.depth, gpu_levels);
  static const uint32_t kProfileLabel = gpu_profile::Label("texture uploads");
  gpu_profile::Mark(s, kProfileLabel);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  t.layout = plume::RenderTextureLayout::COPY_DEST;

  const bool is_3d_data = fetch.Dimension() == TextureDimension::Tex3D;
  // dishonored-nx (2026-10-31; port 104): dishonored_renut_zero_level_recheck: a level all zero in guest memory
  const bool zero_check = fetch.Tiled() && banjo::renut_gpu::ZeroLevelRecheckOn();
  bool any_zero = false;
  // Host array layers (cube faces, stacked layers); a stacked texture's extra
  // layer (StackedLayers) repeats its last one.
  const uint32_t slices = is_3d_data ? 1 : t.stacked ? StackedLayers(t) : t.depth;
  const uint32_t bs = t.info.block_size;
  uint64_t total_upload_bytes = 0;  // deadpool-nx (deadpool_switch_profiler_counters)
  // Port 1547: from the rows as they go to the image, every level: one left out holds nobody knows what.
  const AlphaStore alpha_store = defer_read || gpu_level_count ? AlphaStore::kNone : AlphaStoreOf(t, fetch);
  AlphaRange alpha_range;
  bool alpha_whole = alpha_store != AlphaStore::kNone;
  for (uint32_t level = 0; level < t.mip_levels; ++level) {
    const uint32_t w = std::max(1u, t.width >> level);
    const uint32_t h = std::max(1u, t.height >> level);
    const uint32_t d = is_3d_data ? std::max(1u, t.depth >> level) : 1;
    const uint32_t blocks_w = (w + bs - 1) / bs;
    const uint32_t blocks_h = (h + bs - 1) / bs;

    // Where the level lives: base or mip memory, possibly inside the packed tail.
    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    const uint32_t page = layout.page;
    if (!page) {
      alpha_whole = false;
      continue;
    }
    LevelSource src;
    src.pitch_blocks = layout.pitch_texels / block_width;
    src.height_blocks = layout.height / block_height;
    src.x_blocks = layout.tail_x_blocks;
    src.y_blocks = layout.tail_y_blocks;
    src.z_offset = layout.tail_z;
    const uint32_t level_offset = layout.offset;

    const uint32_t row_bytes = blocks_w * t.info.host_block_bytes;
    // Footprint rows are 256-byte aligned: rows of blocks, or for decoded
    // blocks each of the block_size texel rows a row of blocks holds.
    const uint32_t row_align = t.info.decoded_blocks ? 256u * bs : 256u;
    const uint32_t row_pitch = (row_bytes + row_align - 1) / row_align * row_align;
    const uint32_t slice_pitch = row_pitch * blocks_h;
    for (uint32_t slice = 0; slice < slices; ++slice) {
      const uint32_t guest_slice = std::min(slice, t.depth - 1);
      src.base = GuestPhysicalPtr<const uint8_t>((page << 12) + level_offset +
                                                 guest_slice * layout.slice_bytes);
      const GpuUntiledLevel *on_gpu = nullptr;  // port 1187
      for (uint32_t i = 0; i < gpu_level_count && !on_gpu; ++i)
        if (gpu_levels[i].level == level && gpu_levels[i].slice == slice)
          on_gpu = &gpu_levels[i];
      UploadAllocation staging;
      if (on_gpu)
        staging.ref = on_gpu->rows;
      else
        staging = s.uploads[s.frame].Allocate(uint64_t(slice_pitch) * d, 512);
      if (!on_gpu && !staging)
        return false;
      total_upload_bytes += uint64_t(slice_pitch) * d;
      auto *dst = static_cast<uint8_t *>(staging.cpu);
      if (on_gpu)
        ;  // its rows are made
      else if (defer_read)
        PendTextureFill({t.info, fetch, src, blocks_w, blocks_h, d, dst, row_pitch, slice_pitch});
      else
        ReadLevelParallel(t.info, fetch, src, blocks_w, blocks_h, d, dst, row_pitch, slice_pitch);  // port 171
      for (uint32_t y = 0; alpha_whole && alpha_range.lo && y < blocks_h; ++y)  // (0 is there: no use in the rest)
        AlphaOfRow(alpha_store, dst + size_t(y) * row_pitch, row_bytes, alpha_range);
      if (zero_check && !any_zero)  // dishonored-nx (port 104): the level's storage (a packed tail's: the tail)
        any_zero = GuestLevelZero(src.base, size_t(src.pitch_blocks) * src.height_blocks * t.info.guest_block_bytes *
                                                std::max(1u, layout.depth));
      // Footprints are in texels, block-aligned for compressed formats. Decoded
      // blocks are plain texels, so a level smaller than a block (a small mip)
      // takes only its own part of the decoded block.
      const uint32_t copy_w = std::min(blocks_w * bs, std::max(1u, t.alloc_width >> level));
      const uint32_t copy_h = std::min(blocks_h * bs, std::max(1u, t.alloc_height >> level));
      const plume::RenderBox level_box(0, 0, int32_t(copy_w), int32_t(copy_h), 0, int32_t(d));
      // plume's Vulkan copy takes its extent from the footprint and ignores the
      // box, and Vulkan allows no extent past the level (a compressed one ends
      // at the level's edge instead of a block's): the footprint is the level's
      // part there. D3D12 wants block-aligned footprints, cut by the box.
      const bool vulkan = UsesVulkanBindings();  // banjo-nx: deko3d copies as Vulkan does (the level's extent)
      const uint32_t row_texels = row_pitch / t.info.host_block_bytes * bs;
      if (is_3d_data && t.stacked) {
        // sasrt-nx (2026-10-20, sasrt_renut_deko3d_volume_as_array): each depth slice of the volume into its own layer.
        for (uint32_t z = 0; z < d; ++z) {
          cmd->copyTextureRegion(
              plume::RenderTextureCopyLocation::Subresource(t.texture.get(), level, z),
              plume::RenderTextureCopyLocation::PlacedFootprint(
                  staging.ref.ref, t.info.host, copy_w, copy_h, 1, row_texels,
                  staging.ref.offset + uint64_t(z) * slice_pitch),
              0, 0, 0, nullptr);
        }
      } else if (vulkan && d > 1 && copy_h != blocks_h * bs) {
        // The footprint's height is also its rows per depth slice there, which
        // the staging has blocks_h * bs of: one depth slice at a time.
        for (uint32_t z = 0; z < d; ++z) {
          cmd->copyTextureRegion(
              plume::RenderTextureCopyLocation::Subresource(t.texture.get(), level, slice),
              plume::RenderTextureCopyLocation::PlacedFootprint(
                  staging.ref.ref, t.info.host, copy_w, copy_h, 1, row_texels,
                  staging.ref.offset + uint64_t(z) * slice_pitch),
              0, 0, z, nullptr);
        }
      } else {
        cmd->copyTextureRegion(
            plume::RenderTextureCopyLocation::Subresource(t.texture.get(), level, slice),
            plume::RenderTextureCopyLocation::PlacedFootprint(
                staging.ref.ref, t.info.host, vulkan ? copy_w : blocks_w * bs,
                vulkan ? copy_h : blocks_h * bs, d, row_texels, staging.ref.offset),
            0, 0, 0, !vulkan && t.info.decoded_blocks ? &level_box : nullptr);
      }
    }
  }
  // dishonored-nx (2026-10-31, dishonored_renut_zero_level_recheck; port 104): a tiled upload with an all-zero level: its
  // whole guest data is hashed now and watched (BindTextureLocked) until it changes.
  const bool was_zero = t.zero_levels;
  t.zero_levels = zero_check && any_zero;
  if (t.zero_levels) {
    t.zero_hash = ContentHash(fetch, t);
    t.zero_check_frame = g_frame;
    if (!was_zero)
      ++g_zero_marked;
  }
  if (alpha_whole && alpha_range.any()) {  // port 1547
    t.alpha_lo = alpha_range.lo;
    t.alpha_hi = alpha_range.lo ? alpha_range.hi : uint8_t(255);
    t.alpha_known = !t.alpha_lo ? HostTexture::kAlphaHoles : t.alpha_lo == 255 && t.alpha_hi == 255 ? HostTexture::kAlphaSolid
                                                                                                    : HostTexture::kAlphaRange;
    ++t.alpha_scans;
  }
  banjo::renut_gpu::NoteWorkloadTexUpload(total_upload_bytes);  // deadpool-nx (deadpool_switch_profiler_counters)
  return true;
}

// The host levels a scaled resolve destination gets (HostTexture::extra_levels):
// down to a texel of at least the guest's.
uint32_t ExtraLevels(RenderScale scale) {
  const float factor = scale.Factor();
  return factor > 4.0f ? 3 : factor > 2.0f ? 2 : factor > 1.0f ? 1 : 0;
}

// asura-nx (v1.0.0): a stacked 2D-array texture over a colour resolve destination's tiled 2D slices ("e.g. UE3
// FLUTBlender 16x512 -> 16x16x16", the colour-grading LUT) copied from the resolve, layer by layer (StackedResolveSource,
// CopyStackedResolve); colour targets 32 or less wide and 256 or more tall at 1x (graphics_options.cpp). Off: the texture
// made from guest memory, as before.
REXCVAR_DEFINE_BOOL(asura_renut_stacked_resolve_alias, false, "Banjo/Renut",
                    "From asura-nx: a stacked texture over a colour resolve's tiled slices takes them from the resolve "
                    "(UE3's colour-grading LUT), and tall 32-wide colour targets stay at 1x. false: as before. Read at "
                    "start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
inline bool AsuraStackedResolveAliasOn() {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(asura_renut_stacked_resolve_alias)); });
  return on;
}

// swap_red_blue: the content was stored with X and Z exchanged (a guest
// resolve does that when the destination's X swizzle is not X). 'scale': see
// HostTexture::scale (content the GPU writes only). host_levels: a color
// resolve destination, which gets HostTexture::extra_levels when it is a
// scaled 2D one.
// (port 1439, host code round, 2026-12-27: this and the other functions that run once a texture, target or sampler, or when the
// memory is short, are cold: made for size, not laid out in line with the ways that run every frame)
[[gnu::cold]]
bool Create(HostTexture &t, const TextureFetch &fetch, bool render_target,
            plume::RenderFormat rt_format, bool swap_red_blue = false, RenderScale scale = {},
            bool host_levels = false) {
  const bool own_format =  // asura-nx
      render_target || (AsuraStackedResolveAliasOn() && rt_format != plume::RenderFormat::UNKNOWN);
  ++g_texture_epoch;  // banjo-nx (CPU proposal 2)
  t.base_page = fetch.BasePage();  // banjo-nx (2026-10-27)
  BumpTextureBindings(t);
  u32 width, height, depth;
  fetch.Size(width, height, depth);
  t.dimension = HostDimension(fetch);
  t.alpha_known = false;  // port 1732 (another image; its Upload reads it)
  t.guest_format = fetch.Format();
  t.info = GetTextureFormatInfo(fetch.Format(), AllSigned(fetch));
  // sasrt-nx (2026-11-11, port 75; its formats batch, the diagnostic: renut_diag_formats): the first texture of each
  // guest format / host format.
  if (banjo::renut_gpu::DiagFormatsOn()) {
    static std::vector<uint32_t> seen;
    const plume::RenderFormat host = own_format ? rt_format : t.info.host;  // a resolve destination's: the target's
    const uint32_t key = u32(fetch.Format()) << 16 | u32(host) << 1 | (render_target ? 1u : 0u);
    if (seen.size() < 96 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
      seen.push_back(key);
      RGPU_INFO("[formats] first {} of guest format {} ({}): host format {}, {}x{}",
                render_target ? "resolve destination" : "texture", u32(fetch.Format()),
                GpuTextureFormatName(u32(fetch.Format())), int(host), width, height);
    }
  }
  t.width = width;
  t.height = height;
  t.depth = depth;
  t.scale = scale;
  // No more levels than the size has (GetMaxMipLevels, 0x8263DC20).
  const u32 largest = std::max({width, height, fetch.Dimension() == TextureDimension::Tex3D ? depth : 1u});
  const u32 size_levels = 32 - u32(std::countl_zero(largest));
  t.mip_levels = own_format ? 1 : std::min(fetch.MaxMipLevel() + 1, size_levels);
  t.render_target = render_target;
  plume::RenderFormat format = own_format ? rt_format : t.info.host;
  if (format == plume::RenderFormat::UNKNOWN)
    return false;

  plume::RenderDevice *device = Video::Device();
  plume::RenderTextureDesc desc;
  plume::RenderTextureViewDesc view_desc;
  // fable2-nx (2026-11-25, the black seams at Bowerstone's kerbs): a block format decoded to plain texels (DXT3A, CTX1:
  // TextureFormatInfo::decoded_blocks) is made at the guest's size, not rounded up to whole blocks; only a host
  // block format needs that. Fable 2's terrain blend map is a DXT3A of 891x1023 texels (27 x 31 tiles of 33): made
  // 892x1024, its normalized coordinates spread over one texel more each way and its vertex fetches (point sampled)
  // read the next texel, so each layer's mask ended one vertex short of the kerb's step and that row had no
  // material. The upload already copies a decoded level through a box (alloc_width / alloc_height).
  const uint32_t bs = render_target || t.info.decoded_blocks ? 1 : t.info.block_size;
  const uint32_t w = scale.Size((t.width + bs - 1) / bs * bs);
  const uint32_t h = scale.Size((t.height + bs - 1) / bs * bs);
  t.extra_levels = 0;
  // Port 628 (nier_resolve_dest_levels): the guest's levels for a resolve destination, with host mips off.
  static std::atomic<int8_t> dest_levels_slot{0};  // port 1178
  const bool dest_levels =
      ::rex::LatchedFlag(dest_levels_slot, [] { return bool(REXCVAR_GET(nier_resolve_dest_levels)); });
  if (dest_levels && render_target && host_levels && t.dimension == TextureDimension::Tex2D && !fetch.Stacked() &&
      !banjo::renut_gpu::HostMipsOn())
    t.mip_levels = std::max(1u, std::min({fetch.MaxMipLevel() + 1, size_levels,
                                          32 - u32(std::countl_zero(std::max(w, h)))}));
  // banjo-nx (2026-10-21, banjo_renut_host_mips): off, no host levels at all (as at 1x and below).
  if (render_target && host_levels && t.dimension == TextureDimension::Tex2D &&
      State().texture_mip_ps && banjo::renut_gpu::HostMipsOn()) {
    // No more than the host size has.
    const uint32_t host_levels_max = 32 - uint32_t(std::countl_zero(std::max(w, h)));
    t.extra_levels = std::min(ExtraLevels(scale), host_levels_max - 1);
    t.mip_levels += t.extra_levels;
  }
  t.stacked = fetch.Dimension() == TextureDimension::Tex2D && fetch.Stacked();
  // sasrt-nx (2026-10-20, sasrt_renut_deko3d_volume_as_array): one level only, as a volume's depth halves with each
  // level and an array's layers do not; two slices at least, as a 2D array view takes two layers (StackedLayers).
  if (IsDeko3D() && !render_target && fetch.Dimension() == TextureDimension::Tex3D && t.mip_levels == 1 &&
      t.depth >= 2 && banjo::renut_gpu::Deko3DVolumeAsArrayOn())
    t.stacked = true;
  switch (t.dimension) {
  case TextureDimension::Tex3D:
    if (t.stacked) {
      // Viewed as a 2D array, which takes two layers at least (StackedLayers).
      desc = plume::RenderTextureDesc::Texture(plume::RenderTextureDimension::TEXTURE_2D, w, h, 1,
                                               t.mip_levels, StackedLayers(t), format);
      view_desc = plume::RenderTextureViewDesc::Texture2D(format);
    } else {
      desc = plume::RenderTextureDesc::Texture3D(w, h, t.depth, t.mip_levels, format);
      view_desc = plume::RenderTextureViewDesc::Texture3D(format);
    }
    break;
  case TextureDimension::Cube:
    desc = plume::RenderTextureDesc::Texture(plume::RenderTextureDimension::TEXTURE_2D, w, h, 1,
                                             t.mip_levels, 6, format,
                                             plume::RenderTextureFlag::CUBE);
    view_desc = plume::RenderTextureViewDesc::TextureCube(format);
    t.depth = 6;
    break;
  default:
    desc = plume::RenderTextureDesc::Texture2D(w, h, t.mip_levels, format);
    view_desc = plume::RenderTextureViewDesc::Texture2D(format);
    t.depth = 1;
    break;
  }
  if (render_target || (own_format && IsDeko3D() && t.stacked))  // asura-nx
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  // banjo-nx (2026-10-20): whether the game uses stacked (2D array) or volume textures at all, once each (SASRT's
  // deko3d findings: plume's 2D view of a 2D array, and 3D images; docs/deko3d-port-faq.md).
  if (t.dimension == TextureDimension::Tex3D) {
    static std::atomic<bool> logged_stacked{false}, logged_volume{false};
    std::atomic<bool> &logged = t.stacked ? logged_stacked : logged_volume;
    if (!logged.exchange(true, std::memory_order_relaxed))
      RGPU_INFO("[textures] first {} texture: {}x{}x{}, {} levels, host format {}",
                t.stacked ? "stacked (2D array)" : "volume (3D)", w, h, t.depth, t.mip_levels, int(format));
  }
  t.host_format = format;
  t.alloc_width = w;
  t.alloc_height = h;
  // Beyond what the backends create (plume returns an object without a
  // resource then); Xenos textures are at most 8192 wide/high, and the
  // backends' limit is 16384.
  const uint32_t max_size = scale.Factor() > 1.0f ? kMaxTextureSize * 2 : kMaxTextureSize;
  if (w > max_size || h > max_size || t.depth > kMaxTextureSize)
    return false;
  // blur-nx (2026-11-17, audit #4, blur_renut_texture_pool): a render target's image from the pool when one matches.
  static std::atomic<int8_t> pool_slot{0};  // port 1178
  const bool pool = ::rex::LatchedFlag(pool_slot, [] { return bool(REXCVAR_GET(blur_renut_texture_pool)); });
  t.pool_texture = nullptr;
  t.cond_copy_seeded = t.cond_copy_open = false;  // port 1174: a new image
  if (pool && render_target)
    t.texture = Video::TakePooledLocked(desc);
  const bool pooled = t.texture != nullptr;
  if (!pooled)
    t.texture = device->createTexture(desc);
  if (!TextureCreated(t.texture.get())) {
    t.texture.reset();
    ReportDeviceLost(device);
    return false;
  }
  if (pool && render_target) {
    t.pool_desc = desc;
    t.pool_texture = t.texture.get();
  }
  if (!pooled)
    t.texture->setName("renut texture");

  view_desc.mipLevels = t.mip_levels;
  view_desc.componentMapping = SwizzleMapping(fetch.Swizzle(), swap_red_blue, format, t.view_x_source);
  t.view_desc = view_desc;
  t.view_swizzle = fetch.Swizzle();
  t.view_swap_red_blue = swap_red_blue;
  t.view = t.texture->createTextureView(view_desc);
  if (!t.view)
    return false;
  t.layout = plume::RenderTextureLayout::UNKNOWN;
  t.slot = Video::AllocateTextureSlotLocked();
  if (t.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(t.slot, t.texture.get(), t.view.get());
  NoteSlotOwner(t.slot, t, t.view_swizzle);  // tekken6-nx (2026-11-25)
  return true;
}

// Port 1434 (host code round, 2026-12-27): two dwords at a time (each pair of masks is one instruction's constant).
constexpr uint64_t DescMaskPair(u32 i) { return uint64_t(kDescMask[2 * i + 1]) << 32 | kDescMask[2 * i]; }
[[gnu::always_inline]] inline void MaskedDesc(const FetchPairs &fetch, u32 out[6]) {
  FetchPairs{fetch.w01 & DescMaskPair(0), fetch.w23 & DescMaskPair(1), fetch.w45 & DescMaskPair(2)}.Store(out);
}
[[gnu::always_inline]] inline void MaskedDesc(const TextureFetch &fetch, u32 out[6]) {
  MaskedDesc(FetchPairs::Of(fetch.dword), out);
}
// Whether two fetch constants differ in anything a texture is made from (their MaskedDesc).
[[gnu::always_inline]] inline bool DescDiffers(const TextureFetch &a, const TextureFetch &b) {
  const FetchPairs x = FetchPairs::Of(a.dword), y = FetchPairs::Of(b.dword);
  return (((x.w01 ^ y.w01) & DescMaskPair(0)) | ((x.w23 ^ y.w23) & DescMaskPair(1)) |
          ((x.w45 ^ y.w45) & DescMaskPair(2))) != 0;
}

void UnlinkResolvePointersLocked(const HostTexture &t);  // below

}  // namespace
[[gnu::cold]] HostTexture::~HostTexture() = default;
namespace {

[[gnu::cold]] void Retire(HostTexture &t) {
  t.mips_pending = false;  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips): nothing reads them now
  ++g_texture_epoch;  // banjo-nx (CPU proposal 2)
  ResolveDestGoesLocked(t);  // port 1624
  BumpTextureBindings(t);  // banjo-nx (2026-10-27)
  DepthHandOverForgetLocked(t);  // banjo-nx (2026-10-19, banjo_deko3d_depth_handover)
  CascadeLayersForgetTextureLocked(t);  // ssasr-nx (2026-12-01, ssasr_cascade_layers)
  if (t.slot != UINT32_MAX && t.slot != kInvalidDescriptor) {
    ForgetSlotOwner(t.slot);  // tekken6-nx (2026-11-25)
    Video::FreeTextureSlotLocked(t.slot);
  }
  t.slot = UINT32_MAX;
  if (t.cube_twin) {  // tekken6-nx (2026-11-25)
    Retire(*t.cube_twin);
    t.cube_twin.reset();
    if (g_cube_twins_alive)
      --g_cube_twins_alive;
    t.cube_twin_content = UINT64_MAX;
  }
  for (HostTexture::SwizzleView &v : t.swizzle_views) {
    ForgetSlotOwner(v.slot);  // tekken6-nx (2026-11-25)
    Video::FreeTextureSlotLocked(v.slot);
    Video::RetireLocked(std::move(v.view));
  }
  t.swizzle_views.clear();
  if (t.level0_slot != UINT32_MAX && t.level0_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.level0_slot);
  t.level0_slot = UINT32_MAX;
  Video::RetireLocked(std::move(t.level0_view));
  for (uint32_t i = 1; i < std::size(t.level_views); ++i) {  // port 1309
    if (!t.level_views[i])
      continue;
    if (t.level_slots[i] != UINT32_MAX && t.level_slots[i] != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(t.level_slots[i]);
    t.level_slots[i] = UINT32_MAX;
    if (t.level_framebuffers[i])
      Video::RetireLocked(std::move(t.level_framebuffers[i]));
    Video::RetireLocked(std::move(t.level_views[i]));
  }
  Video::RetireLocked(std::move(t.copy_framebuffer));  // banjo-nx (2026-10-18)
  if (t.dmc_depth_float_framebuffer) [[unlikely]]  // dmc_devil-nx (dmc_gpu_depth_resolve_float_only_fb)
    Video::RetireLocked(std::move(t.dmc_depth_float_framebuffer));
  if (!t.stacked_layer_framebuffers.empty() || !t.stacked_layer_views.empty()) [[unlikely]] {  // asura-nx
    for (auto &fb : t.stacked_layer_framebuffers)
      Video::RetireLocked(std::move(fb));
    t.stacked_layer_framebuffers.clear();
    for (auto &lv : t.stacked_layer_views)
      Video::RetireLocked(std::move(lv));
    t.stacked_layer_views.clear();
  }
  Video::RetireLocked(std::move(t.view));
  // blur-nx (2026-11-17, audit #4, blur_renut_texture_pool): the image Create made for it, back to the pool.
  if (t.texture && t.pool_texture == t.texture.get())
    Video::RetirePooledLocked(std::move(t.texture), t.pool_desc);
  else
    Video::RetireLocked(std::move(t.texture));
  t.pool_texture = nullptr;
  if (t.words) {
    for (HostTexture::WordsView &v : t.words_views) {  // banjo-nx (banjo_gpu_depth_words_view)
      if (v.slot != UINT32_MAX && v.slot != kInvalidDescriptor)
        Video::FreeTextureSlotLocked(v.slot);
      Video::RetireLocked(std::move(v.view));
    }
    t.words_views.clear();
    Video::RetireLocked(std::move(t.depth_framebuffer));
    Retire(*t.words);
    t.words.reset();
    g_depth_words.erase_value(&t);
  }
  if (t.render_target)
    UnlinkResolvePointersLocked(t);  // port 1435: the same steps, written out here before
}

// Two descriptions of the same data: the same memory, format, endianness, size
// and dimension (fetch dwords 1, 2 and the dimension in 5). Fetch constants of
// the same memory may still differ in pitch, swizzle or mip fields.
[[gnu::always_inline]] inline bool SameData(const u32 a[6], const u32 b[6]) {
  constexpr u32 kDimensionMask = 0x600u;  // fetch dword 5 bits 9-10
  return ((a[1] ^ b[1]) | (a[2] ^ b[2]) | ((a[5] ^ b[5]) & kDimensionMask)) == 0;
}

// fable2-nx (2026-11-13, the logo flashes): a texture the GPU wrote, read through the _AS_16_16_16_16 twin of its format
// (8_8_8_8 / 50, 2_10_10_10 / 54, 10_11_11 / 55, 11_11_10 / 56). The twin is the same memory layout, only filtered at 16
// bits on the console. Fable 2 resolves its 280x180 bloom levels as 2_10_10_10 and samples them as
// 2_10_10_10_AS_16_16_16_16: without this the resolve's texture was dropped at every fetch and remade from guest memory,
// which the resolve never wrote (the white frames in the Lionhead logo, "[flash] ... dropped for a fetch of other data").
// Only for GPU-written textures: its image holds the values (unorm) either format reads.
u32 BaseOfTwin(u32 format) {
  switch (format) {
  case 50: return 6;
  case 54: return 7;
  case 55: return 16;
  case 56: return 17;
  default: return format;
  }
}

bool SameDataOrTwin(const u32 a[6], const u32 b[6]) {
  if (SameData(a, b))
    return true;
  constexpr u32 kFormatBits = 0x3Fu;
  constexpr u32 kDimensionMask = 0x600u;
  return ((a[1] ^ b[1]) & ~kFormatBits) == 0 && BaseOfTwin(a[1] & kFormatBits) == BaseOfTwin(b[1] & kFormatBits) &&
         a[2] == b[2] && (a[5] & kDimensionMask) == (b[5] & kDimensionMask);
}

// sasrt-nx (2026-10-21, sasrt_renut_texture_keep_on_signs): two descriptions that differ only in the component signs (dword 0
// bits 2-9), both or neither all signed (the only part of the signs Create uses: AllSigned).
bool SignsOnly(const u32 a[6], const u32 b[6]) {
  constexpr u32 kSigns = 0x3FCu;
  if (((a[0] ^ b[0]) & ~kSigns) != 0 || std::memcmp(a + 1, b + 1, 5 * sizeof(u32)) != 0)
    return false;
  const auto all_signed = [](u32 w) { return (w & kSigns) == 0x154u; };  // TextureSign::Signed (1) in all four
  return all_signed(a[0]) == all_signed(b[0]) && banjo::renut_gpu::TextureKeepOnSignsOn();
}

HostTexture *DepthWordsSource(const TextureFetch &fetch);  // below (sasrt-nx 2026-11-22: ResolvedAlias asks it)

// The resolve destination another header wrote this texture's memory through,
// when it holds the same data (SameData). Only the GPU has what the resolve
// wrote.
// Port 1434 (host code round, 2026-12-27): the page no resolve wrote, the destination's own header and the same data in
// line; the rest (the twins, the page's earlier destinations, their log lines) out of line.
HostTexture *ResolvedAliasOther(HostTexture *resolved, u32 texture_va, const TextureFetch &fetch, const u32 desc[6]);
[[gnu::always_inline]] inline HostTexture *ResolvedAlias(u32 texture_va, const TextureFetch &fetch, const u32 desc[6]) {
  HostTexture *const *latest = g_resolve_targets.find(fetch.BasePage());
  if (!latest)
    return nullptr;
  HostTexture *resolved = *latest;
  if (resolved->guest_va == texture_va || !resolved->texture)
    return nullptr;
  return SameData(resolved->desc, desc) ? resolved : ResolvedAliasOther(resolved, texture_va, fetch, desc);
}
[[gnu::noinline]] HostTexture *ResolvedAliasOther(HostTexture *resolved, u32 texture_va, const TextureFetch &fetch,
                                                  const u32 desc[6]) {
  if (SameDataOrTwin(resolved->desc, desc))  // fable2-nx: or its _AS_16_16_16_16 twin
    return resolved;
  // blur-nx (2026-11-10, port 76; its key 211: blur_renut_expand_alias): an EXPAND resolve sampled as its FLOAT twin, or
  // the other way (16_EXPAND / 16_FLOAT, 16_16_ / 16_16_FLOAT, 16_16_16_16_ / 16_16_16_16_FLOAT): the same memory, size,
  // endianness and dimension, only the format field differs, and the reference reads both as half floats (the SDK's
  // d3d12 texture_cache.cpp). Blur resolves its 640x360 HDR downsample as 16_16_16_16_EXPAND and reads it as
  // 16_16_16_16_FLOAT: without this the texture was made from guest memory, which the resolve never wrote (no bloom).
  // Only a destination the resolve made in half floats (its EDRAM format's host format).
  if (banjo::renut_gpu::ExpandAliasOn()) {
    constexpr u32 kFormatBits = 0x3Fu;
    constexpr u32 kDimensionMask = 0x600u;
    const u32 a = resolved->desc[1] & kFormatBits, b = desc[1] & kFormatBits;
    const auto twins = [](u32 x, u32 y) { return x >= 27 && x <= 29 && y == x + 3; };
    const bool half = resolved->host_format == plume::RenderFormat::R16_FLOAT ||
                      resolved->host_format == plume::RenderFormat::R16G16_FLOAT ||
                      resolved->host_format == plume::RenderFormat::R16G16B16A16_FLOAT;
    if (half && (twins(a, b) || twins(b, a)) && ((resolved->desc[1] ^ desc[1]) & ~kFormatBits) == 0 &&
        resolved->desc[2] == desc[2] && ((resolved->desc[5] ^ desc[5]) & kDimensionMask) == 0) {
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[renut] texture {:08X} (format {}) reads resolve destination {:08X} ({}x{} format {}) through its "
                  "texture (blur_renut_expand_alias)", texture_va, b, resolved->guest_va, resolved->width,
                  resolved->height, a);
      return resolved;
    }
  }
  // sasrt-nx (2026-11-20, sasrt_resolve_alias_previous; port 257): an earlier destination of this page with the read's
  // own description (the same memory, format, size and dimension), whose image holds that resolve's content.
  // sasrt-nx (2026-11-22): not for a read of the latest destination's depth words (an 8_8_8_8 texture of a depth
  // resolve's size, DepthWordsSource): those words are what the read wants, through the depth words path after this.
  // An older RGBA8 resolve on the same page took such a read instead: SASRT's EDRAM depth restore copy (A393B1E0) drew
  // that colour as depth, and below 1x (dynamic resolution) its race showed vertical stripes of sky and sea through
  // the far scenery (console, 1 player, 2026-11-22; gone with this key off).
  if (!g_resolve_targets_previous.empty() && !(resolved->words && DepthWordsSource(fetch) == resolved)) {
    auto p = g_resolve_targets_previous.find(fetch.BasePage());
    if (p != g_resolve_targets_previous.end()) {
      for (HostTexture *earlier : p->second) {
        if (earlier && earlier->texture && earlier->guest_va != texture_va && SameData(earlier->desc, desc)) {
          static uint32_t logged = 0;
          if (logged++ < 16)
            RGPU_INFO("[renut] texture {:08X} (format {}) reads the earlier resolve destination {:08X} ({}x{}) of its "
                      "page, not the latest {:08X} (format {}) (sasrt_resolve_alias_previous)", texture_va,
                      u32(fetch.Format()), earlier->guest_va, earlier->width, earlier->height, resolved->guest_va,
                      u32(resolved->guest_format));
          return earlier;
        }
      }
    }
  }
  return nullptr;
}

// The depth resolve whose words a texture described by 'fetch' reads: a
// 32-bit 8_8_8_8 texture over a depth resolve destination's memory, of its
// size.
HostTexture *DepthWordsSource(const TextureFetch &fetch) {
  if (fetch.Format() != GpuTextureFormat::Fmt8_8_8_8 || g_depth_words.empty())
    return nullptr;
  HostTexture *const *words = g_depth_words.find(fetch.BasePage());
  if (!words)
    return nullptr;
  HostTexture *source = *words;
  u32 width, height, depth;
  fetch.Size(width, height, depth);
  if (!source->words || source->width != width || source->height != height)
    return nullptr;
  return source;
}

// banjo-nx (banjo_gpu_depth_words_view, package 28): the slot of a view of the depth resolve's words that 't' (a
// texture over its memory) samples instead of its own copy, or UINT32_MAX (then the copy). The copy is of the whole
// words texture into a texture of the same format, size and one level, made at the first bind after each resolve, and
// every draw binds its textures again: the draws after a resolve read its words either way. So only a texture of that
// format, size and one level, sampled through its own view's description with the fetch's swizzle.
uint32_t WordsViewSlot(HostTexture &t, HostTexture &source, u32 swizzle) {
  if (!banjo::renut_gpu::DepthWordsViewOn() || !source.words || !source.words->texture ||
      t.host_format != kDepthResolveWordsFormat || t.dimension != TextureDimension::Tex2D || t.stacked ||
      t.mip_levels != 1 || t.alloc_width != source.words->alloc_width || t.alloc_height != source.words->alloc_height)
    return UINT32_MAX;
  for (const HostTexture::WordsView &v : source.words_views) {
    if (v.swizzle == swizzle)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  desc.mipLevels = 1;
  desc.componentMapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format, t.view_x_source);
  HostTexture::WordsView v;
  v.swizzle = swizzle;
  if (!MakeViewSlotLocked(source.words->texture.get(), desc, v.view, v.slot))
    return UINT32_MAX;
  ++g_texture_epoch;  // banjo-nx (CPU proposal 2): a new view
  source.words_views.push_back(std::move(v));
  return source.words_views.back().slot;
}

// Copies the depth resolve's words into 't' (of the source's scale) when it
// has resolved again.
void CopyDepthWords(HostTexture &t, HostTexture &source) {
  if (t.copied_resolve == source.resolves)
    return;
  FlushResolveMipsLocked(t);  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips)
  ++g_texture_epoch;  // banjo-nx (CPU proposal 2)
  plume::RenderCommandList *cmd = State().command_list;
  TransitionTextureLocked(source.words.get(), plume::RenderTextureLayout::COPY_SOURCE);
  TransitionTextureLocked(&t, plume::RenderTextureLayout::COPY_DEST);
  // renut-ultimate (port 64, 2026-11-10, sasrt-nx's GPU hang): never past either image (the copy is not checked below).
  const uint32_t copy_w = std::min({t.scale.Size(t.width), t.alloc_width, source.words->alloc_width});
  const uint32_t copy_h = std::min({t.scale.Size(t.height), t.alloc_height, source.words->alloc_height});
  if (copy_w != t.scale.Size(t.width) || copy_h != t.scale.Size(t.height)) {
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_WARN("[renut] depth words copy into {:08X} clamped to {}x{} (its image {}x{}, the words {}x{}, the scale's "
                "size {}x{})", t.guest_va, copy_w, copy_h, t.alloc_width, t.alloc_height, source.words->alloc_width,
                source.words->alloc_height, t.scale.Size(t.width), t.scale.Size(t.height));
  }
  const plume::RenderBox box(0, 0, int32_t(copy_w), int32_t(copy_h));
  t.resolve_signature = 0;  // banjo-nx (banjo_renut_resolve_skip)
  t.alpha_known = false;  // port 1547
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(t.texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::Subresource(source.words->texture.get()),
                         0, 0, 0, &box);
  t.copied_resolve = source.resolves;
  t.uploaded = true;
}

// asura-nx (asura_renut_stacked_resolve_alias):
// Color resolve destination whose tiled 2D slices a stacked 2D array texture
// aliases at the same physical base page (e.g. UE3 FLUTBlender 16x512 ->
// 16x16x16).
HostTexture *StackedResolveSource(const TextureFetch &fetch) {
  if (fetch.Dimension() != TextureDimension::Tex2D || !fetch.Stacked() ||
      !fetch.Tiled() || g_resolve_targets.empty())
    return nullptr;
  HostTexture *const *latest = g_resolve_targets.find(fetch.BasePage());
  if (!latest || !*latest)
    return nullptr;
  HostTexture *source = *latest;
  if (!source->texture || source->dimension != TextureDimension::Tex2D ||
      source->stacked || source->words ||
      source->guest_format != fetch.Format())
    return nullptr;
  u32 width, height, depth;
  fetch.Size(width, height, depth);
  const u32 slice_stride = (height + 31u) & ~31u;
  if (width == 0 || height == 0 || depth < 2 || source->width != width ||
      source->height < slice_stride * (depth - 1u) + height)
    return nullptr;
  return source;
}

uint32_t Level0Slot(HostTexture &t);

void CopyStackedResolve(HostTexture &t, HostTexture &source) {
  if (source.color_resolve_seq == 0 ||
      t.copied_resolve == source.color_resolve_seq)
    return;
  FlushResolveMipsLocked(source);
  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  if (!cmd || !t.texture || !source.texture)
    return;
  const uint32_t slice_stride = (t.height + 31u) & ~31u;
  const uint32_t copy_w =
      std::min({t.scale.Size(t.width), t.alloc_width, source.alloc_width});
  const uint32_t copy_h = std::min(t.scale.Size(t.height), t.alloc_height);
  const uint32_t layers = StackedLayers(t);
  if (IsDeko3D() && s.resolve_copy_ps && s.present_vs && t.stacked &&
      t.host_format == source.host_format && layers > 0 && copy_w > 0 &&
      copy_h > 0) {
    auto &pipeline = s.resolve_copy_pipelines[uint32_t(t.host_format)];
    if (!pipeline) {
      plume::RenderGraphicsPipelineDesc pdesc;
      pdesc.pipelineLayout = s.utility_layout.get();
      pdesc.vertexShader = s.present_vs.get();
      pdesc.pixelShader = s.resolve_copy_ps.get();
      pdesc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
      pdesc.cullMode = plume::RenderCullMode::NONE;
      pdesc.renderTargetCount = 1;
      pdesc.renderTargetFormat[0] = t.host_format;
      pdesc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
      pdesc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
      pipeline = s.device->createGraphicsPipeline(pdesc);
      if (pipeline)
        pipeline->setName("renut resolve copy");
    }
    const uint32_t source_slot = Level0Slot(source);
    bool ready = pipeline != nullptr && source_slot != kInvalidDescriptor;
    if (ready && t.stacked_layer_framebuffers.size() < layers) {
      t.stacked_layer_views.reserve(layers);
      t.stacked_layer_framebuffers.reserve(layers);
      for (uint32_t z = uint32_t(t.stacked_layer_framebuffers.size());
           z < layers; ++z) {
        plume::RenderTextureViewDesc vdesc =
            plume::RenderTextureViewDesc::Texture2D(t.host_format);
        vdesc.mipSlice = 0;
        vdesc.mipLevels = 1;
        vdesc.arrayIndex = z;
        vdesc.arraySize = 1;
        auto lv = t.texture->createTextureView(vdesc);
        if (!lv) {
          ready = false;
          break;
        }
        const plume::RenderTexture *att = t.texture.get();
        const plume::RenderTextureView *att_view = lv.get();
        plume::RenderFramebufferDesc fbdesc(&att, 1);
        fbdesc.colorAttachmentViews = &att_view;
        auto fb = s.device->createFramebuffer(fbdesc);
        if (!fb) {
          Video::RetireLocked(std::move(lv));
          ready = false;
          break;
        }
        t.stacked_layer_views.push_back(std::move(lv));
        t.stacked_layer_framebuffers.push_back(std::move(fb));
      }
    }
    if (ready) {
      static uint32_t kCopyStackedLabel = UINT32_MAX;
      const bool timed = gpu_profile::Timed();
      if (timed) {
        if (kCopyStackedLabel == UINT32_MAX)
          kCopyStackedLabel = gpu_profile::Label("CopyStackedResolve (3D)");
        gpu_profile::Mark(s, kCopyStackedLabel);
      }
      TransitionTextureLocked(&source, plume::RenderTextureLayout::SHADER_READ);
      TransitionTextureLocked(&t, plume::RenderTextureLayout::COLOR_WRITE);
      bool bound = false;
      for (uint32_t z = 0; z < layers; ++z) {
        const uint32_t src_z = std::min(z, t.depth - 1u);
        const uint32_t src_y = source.scale.Size(src_z * slice_stride);
        if (src_y >= source.alloc_height)
          break;
        const uint32_t h = std::min(copy_h, source.alloc_height - src_y);
        if (h == 0)
          break;
        cmd->setFramebuffer(t.stacked_layer_framebuffers[z].get());
        if (!bound) {
          cmd->setViewports(plume::RenderViewport(
              0.0f, 0.0f, float(t.alloc_width), float(t.alloc_height)));
          cmd->setGraphicsPipelineLayout(s.utility_layout.get());
          cmd->setPipeline(pipeline.get());
          cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
          cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
          bound = true;
        }
        cmd->setScissors(plume::RenderRect(0, 0, int32_t(copy_w), int32_t(h)));
        UtilityPush push{};
        push.scale[0] = 1.0f;
        push.scale[1] = 1.0f;
        push.translate[0] = 0.0f;
        push.translate[1] = float(src_y);
        push.texture_index = source_slot;
        push.sampler_index = kPointClampSamplerSlot;
        cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
        if (timed)
          gpu_profile::CountDraw(s, kCopyStackedLabel);
        cmd->drawInstanced(3, 1, 0, 0);
      }
      TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
      if (bound)
        ForgetBoundGraphicsStateLocked();
      t.copied_resolve = source.color_resolve_seq;
      t.uploaded = true;
      static uint32_t logged_3d = 0;
      if (logged_3d++ < 8)
        RGPU_INFO("[renut] copied {} slices ({}x{}, stride {}) via 3D draw "
                  "from 2D resolve {:08X} ({}x{}) into stacked {:08X}",
                  t.depth, copy_w, copy_h, slice_stride, source.guest_va,
                  source.width, source.height, t.guest_va);
      return;
    }
  }
  TransitionTextureLocked(&source, plume::RenderTextureLayout::COPY_SOURCE);
  TransitionTextureLocked(&t, plume::RenderTextureLayout::COPY_DEST);
  for (uint32_t z = 0; z < layers; ++z) {
    const uint32_t src_z = std::min(z, t.depth - 1u);
    const uint32_t src_y = source.scale.Size(src_z * slice_stride);
    if (src_y >= source.alloc_height)
      break;
    const uint32_t h = std::min(copy_h, source.alloc_height - src_y);
    if (h == 0 || copy_w == 0)
      break;
    const plume::RenderBox box(0, int32_t(src_y), int32_t(copy_w),
                               int32_t(src_y + h));
    t.alpha_known = false;  // port 1547
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::Subresource(t.texture.get(), 0, z),
        plume::RenderTextureCopyLocation::Subresource(source.texture.get(), 0,
                                                      0),
        0, 0, 0, &box);
  }
  t.copied_resolve = source.color_resolve_seq;
  t.uploaded = true;
  static uint32_t logged = 0;
  if (logged++ < 8)
    RGPU_INFO("[renut] copied {} slices ({}x{}, stride {}) from 2D resolve "
              "{:08X} ({}x{}) into stacked {:08X}",
              t.depth, copy_w, copy_h, slice_stride, source.guest_va,
              source.width, source.height, t.guest_va);
}

// blur-nx (2026-11-10, port 76; its key 212: blur_renut_resolve_keep_dest): colour formats a converting draw writes and
// reads exactly (render/draw.cpp has the same list). renut-ultimate (port 76): with R10G10B10A2_UNORM, 2_10_10_10's host
// format since port 75 (renut_format_10bit_exact; R16G16B16A16_UNORM, in blur-nx's list, before it).
bool ConvertibleResolveFormat(plume::RenderFormat f) {
  switch (f) {
  case plume::RenderFormat::R8G8B8A8_UNORM:
  case plume::RenderFormat::B8G8R8A8_UNORM:
  case plume::RenderFormat::R16G16B16A16_UNORM:
  case plume::RenderFormat::R10G10B10A2_UNORM:
  case plume::RenderFormat::R16G16B16A16_FLOAT:
  case plume::RenderFormat::R16G16_UNORM:
  case plume::RenderFormat::R16G16_FLOAT:
  case plume::RenderFormat::R16_FLOAT:
  case plume::RenderFormat::R32_FLOAT:
  case plume::RenderFormat::R32G32_FLOAT:
    return true;
  case plume::RenderFormat::R11G11B10_FLOAT: {  // asura-nx (asura_renut_fixed16_bias, draw.cpp)
    static const bool on = REXCVAR_QUERY(bool, asura_renut_fixed16_bias);
    return on;
  }
  default:
    return false;
  }
}

// blur-nx (2026-11-17, the Renut audit's #5): why ResolveTarget made a destination (ResolveRemakeReport): 1 none at the
// address, 2 a texture there, not a target, 3 another fetch description, 4 no image, 5 another host format, 6 another
// scale, 7 another allocated size; and render-target host textures released (by memory freed, idle, cold).
std::atomic<uint64_t> g_rt_made[8];
std::atomic<uint64_t> g_rt_released_memory{0}, g_rt_released_idle{0}, g_rt_released_cold{0};
void CountRtRelease(const HostTexture *t, std::atomic<uint64_t> &n) {
  if (t && t->render_target)
    n.fetch_add(1, std::memory_order_relaxed);
}

// Port 972 (spacemarine-nx c6c5d7a5; rules in render/alt_resolve_rule.h): the alternate-format resolve destinations parked at
// their addresses. Parked as ParkLocked parks (the bound sets and memo made again, the hand-over let go, no resolve pointer
// left at it), taken back as TakeParkedLocked takes (it becomes the slot's texture, and the one it replaces is parked in
// its turn). Everything parked goes when the parked textures do (DropParkedTexturesLocked) and an address's when its
// host texture is released (ReleaseHostTextureLocked).
uint64_t HostTextureBytes(const HostTexture &t);  // further down
struct AltResolveTexture {
  u32 va = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  uint64_t bytes = 0;
  std::unique_ptr<HostTexture> t;
};
std::vector<AltResolveTexture> g_rt_alt;
uint64_t g_rt_alt_bytes = 0;
uint64_t g_rt_alt_parked = 0, g_rt_alt_taken = 0;

bool AltResolveOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(spacemarine_renut_resolve_alt_cache)); });
  return on;
}
bool AltResolveScaleOn() {  // port 1066
  static const bool on = REXCVAR_GET(renut_resolve_alt_scale);
  return on && banjo::renut_gpu::g_ab_off_plain != 866;
}

void UnlinkResolvePointersLocked(const HostTexture &t) {
  ResolveDestGoesLocked(t);  // port 1624
  g_resolve_targets.erase_value(const_cast<HostTexture *>(&t));  // (compared only)
  // sasrt-nx (2026-11-20, sasrt_resolve_alias_previous; port 257): no earlier destination left pointing at it.
  for (auto it = g_resolve_targets_previous.begin(); it != g_resolve_targets_previous.end();) {
    auto &p = it->second;
    if (p[1] == &t)
      p[1] = nullptr;
    if (p[0] == &t) {
      p[0] = p[1];
      p[1] = nullptr;
    }
    it = p[0] ? std::next(it) : g_resolve_targets_previous.erase(it);
  }
}

void EvictAltResolveAtLocked(size_t i, bool retire) {
  if (i >= g_rt_alt.size())
    return;
  if (retire && g_rt_alt[i].t)
    Retire(*g_rt_alt[i].t);
  g_rt_alt_bytes -= std::min(g_rt_alt_bytes, g_rt_alt[i].bytes);
  g_rt_alt.erase(g_rt_alt.begin() + std::ptrdiff_t(i));
}

void DrainAltResolveLocked() {
  while (!g_rt_alt.empty())
    EvictAltResolveAtLocked(g_rt_alt.size() - 1, true);
}

void DropAltResolveForVaLocked(u32 va) {
  for (size_t i = g_rt_alt.size(); i-- > 0;) {
    if (g_rt_alt[i].va == va)
      EvictAltResolveAtLocked(i, true);
  }
}

// 'slot' leaves its address (null after): parked when its bytes may be, retired when not.
void ParkAltResolveLocked(u32 va, std::unique_ptr<HostTexture> &slot) {
  const uint64_t bytes = HostTextureBytes(*slot);
  if (!AltResolveMayPark(bytes)) {
    Retire(*slot);
    slot.reset();
    return;
  }
  slot->mips_pending = false;  // nothing reads them now (as Retire)
  ++g_texture_epoch;
  BumpTextureBindings(*slot);
  if (slot->handed_from || slot->held_current)
    slot->resolve_signature = 0;  // port 1066: its content goes with the hand-over: taken back, it does not hold that resolve
  DepthHandOverForgetLocked(*slot);
  UnlinkResolvePointersLocked(*slot);
  ForgetTextureMemo(va);
  AltResolveTexture entry;
  entry.va = va;
  entry.format = slot->host_format;
  entry.bytes = bytes;
  entry.t = std::move(slot);
  g_rt_alt_bytes += entry.bytes;
  g_rt_alt.push_back(std::move(entry));
  ++g_rt_alt_parked;
  while (!g_rt_alt.empty() && AltResolveOverBudget(g_rt_alt.size(), g_rt_alt_bytes))
    EvictAltResolveAtLocked(0, true);  // the oldest first
}

// The parked destination of 'va' in 'format' (the same description, scale and size), put in 'slot', whose texture is
// parked in its turn. False: none, nothing changed.
bool TakeAltResolveLocked(u32 va, plume::RenderFormat format, RenderScale scale, const u32 desc[6],
                          std::unique_ptr<HostTexture> &slot) {
  if (g_rt_alt.empty() || !slot)
    return false;
  for (size_t i = g_rt_alt.size(); i-- > 0;) {
    AltResolveTexture &e = g_rt_alt[i];
    if (e.t && AltResolveStale(e.t->used_frame, g_frame)) {  // port 1066: a scale (or format) no longer asked for
      EvictAltResolveAtLocked(i, true);
      continue;
    }
    if (!e.t || !AltResolveMatches(e.va, va, e.format == format, e.t->texture != nullptr, e.t->render_target,
                                   e.t->scale == scale,
                                   e.t->alloc_width == scale.Size(e.t->width) &&
                                       e.t->alloc_height == scale.Size(e.t->height),
                                   std::memcmp(e.t->desc, desc, 6 * sizeof(u32)) == 0))
      continue;
    std::unique_ptr<HostTexture> back = std::move(e.t);
    EvictAltResolveAtLocked(i, false);
    ParkAltResolveLocked(va, slot);  // the current one (retired when it may not be parked): slot is null after
    slot = std::move(back);
    slot->used_frame = g_frame;
    ++g_texture_epoch;
    BumpTextureBindings(*slot);
    ForgetTextureMemo(va);
    if (const uint64_t n = ++g_rt_alt_taken; (n & (n - 1)) == 0)
      RGPU_INFO("[renut] {} alternate resolve destinations taken back, {} parked so far (spacemarine_renut_resolve_alt_"
                "cache, renut_resolve_alt_scale)", g_rt_alt_taken, g_rt_alt_parked);
    return true;
  }
  return false;
}

// Port 1078 (kanelynch-nx and spongebob-nx, both from Transformers3DOTM-NX; rules in render/level_texture_rule.h): the levels
// colour resolves wrote, each a one-level texture in the resolve's format (GetResolveLevelTextureLocked, below), read by a fetch
// of that level alone (LevelTextureFor). Transformers' bloom pyramid resolves into levels 1-4 of two textures and reads each back
// through such a fetch: every step read the full-size level 0. The peers kept them for good; here one goes with its texture
// (ReleaseHostTextureLocked), with its memory (ReleaseHostTexturesInMemoryLocked), when its header describes other data, when the
// CPU locked its bytes to write them (the ring of renut_lock_whole_hash), when the longest unused of too many, and under the same
// pressure and terms as the other textures only the GPU has.
struct LevelTexture {
  u32 va = 0, level = 0;
  u32 desc[6] = {};         // the whole texture's description (MaskedDesc)
  u32 first = 0, end = 0;   // the level's physical bytes; end 0: not known
  uint64_t lock_seen = 0;   // the last CPU lock before its last resolve or check
  uint64_t bytes = 0;       // host bytes
  std::unique_ptr<HostTexture> t;
};
std::vector<LevelTexture> g_level_textures;
uint64_t g_level_texture_bytes = 0;
uint64_t g_level_textures_made = 0, g_level_texture_binds = 0;

void DropLevelTextureAtLocked(size_t i) {
  if (i >= g_level_textures.size())
    return;
  LevelTexture e = std::move(g_level_textures[i]);
  g_level_textures.erase(g_level_textures.begin() + std::ptrdiff_t(i));
  g_level_texture_bytes -= std::min(g_level_texture_bytes, e.bytes);
  if (e.t)
    Retire(*e.t);  // (its bindings' epochs and any hand-over too)
}

template <typename Which>
void DropLevelTexturesLocked(const Which &which) {
  for (size_t i = g_level_textures.size(); i-- > 0;) {
    if (which(g_level_textures[i]))
      DropLevelTextureAtLocked(i);
  }
}

bool LevelTexturesOnLocked() {
  static const bool on = REXCVAR_GET(renut_resolve_level_textures);
  const bool now = on && banjo::renut_gpu::g_ab_off_plain != 878;
  if (!now && !g_level_textures.empty()) [[unlikely]]  // the A/B half changed: the binds that read one are made again
    DropLevelTexturesLocked([](const LevelTexture &) { return true; });
  return now;
}

// Whether the CPU locked the level's bytes to write them since its last resolve or check (a lock more than 64 locks old is not
// seen, as in LockedSinceCheck: checked at every bind and frame).
bool LevelLockedToWriteLocked(LevelTexture &e) {
  const uint64_t now = g_lock_serial.load(std::memory_order_acquire);
  const uint64_t seen = e.lock_seen;
  if (now == seen || !e.end)
    return false;
  e.lock_seen = now;
  for (uint64_t s = std::max<uint64_t>(seen, now >= 64 ? now - 64 : 0) + 1; s <= now; ++s) {
    const LockRange &r = g_lock_ranges[s & 63];
    if (r.serial.load(std::memory_order_acquire) == s &&
        LockWritesLevel(r.read_only.load(std::memory_order_relaxed) != 0, r.first.load(std::memory_order_relaxed),
                        r.end.load(std::memory_order_relaxed), e.first, e.end))
      return true;
  }
  return false;
}

bool SameLevelTextureData(const u32 a[6], const u32 b[6]) {
  return SameDataOrTwin(a, b) && (a[5] >> 12) == (b[5] >> 12);  // and the same mip address
}

// Port 1320 (renut_reinterpreted_resolves): the resolve destination, and the levels resolves wrote of the same texture.
void ReadBackReinterpretedResolveLocked(HostTexture &dest) {
  if (dest.words)
    return;
  TextureFetch fetch;
  std::memcpy(fetch.dword, dest.desc, sizeof(dest.desc));
  ReadBackReinterpretedLocked(dest, fetch, 0);
  for (LevelTexture &e : g_level_textures) {
    if (e.t && e.va == dest.guest_va && SameLevelTextureData(e.desc, dest.desc))
      ReadBackReinterpretedLocked(*e.t, fetch, e.level);
  }
}

// The resolved level a fetch of 'texture_va' reads ('desc': the description BindTextureLocked took), or null. The mip range is
// the device's: SetTexture and the sampler states write it there.
HostTexture *LevelTextureFor(u32 texture_va, const TextureFetch &device_fetch, const u32 desc[6]) {
  if (g_level_textures.empty())
    return nullptr;
  const u32 level = SingleLevelFetched(device_fetch.MinMipLevel(), device_fetch.MaxMipLevel(),
                                       device_fetch.MipFilter() == TextureFilter::BaseMap);
  if (!level || !LevelTexturesOnLocked())
    return nullptr;
  for (size_t i = 0; i < g_level_textures.size(); ++i) {
    LevelTexture &e = g_level_textures[i];
    if (e.va != texture_va || e.level != level)
      continue;
    if (!e.t || !e.t->texture || !SameLevelTextureData(e.desc, desc))
      return nullptr;
    if (LevelLockedToWriteLocked(e)) {
      DropLevelTextureAtLocked(i);
      return nullptr;
    }
    ++g_level_texture_binds;
    return e.t.get();
  }
  return nullptr;
}

// At each frame's start: the CPU's writes, whether or not something binds the level.
void CheckLevelTexturesLocked() {
  if (!g_level_textures.empty() && LevelTexturesOnLocked())
    DropLevelTexturesLocked([](LevelTexture &e) { return LevelLockedToWriteLocked(e); });
}

// The evictions of g_textures' idle ones (EvictIdleTexturesLocked, EvictColdTexturesLocked), for these: only the GPU has their
// content.
void EvictLevelTexturesLocked(uint64_t limit) {
  if (!banjo::renut_gpu::KeepGpuWritten())
    DropLevelTexturesLocked([limit](const LevelTexture &e) { return !e.t || LevelTextureOld(e.t->used_frame, g_frame, limit); });
}

// Port 1434 (host code round, 2026-12-27): ResolveTarget's destination is missing or not as asked (format, scale, size,
// description): kept and converted into, exchanged with a parked one, or made (again). False: it could not be made. Apart
// from ResolveTarget: at nearly every resolve the destination is as asked, and then none of this did anything.
[[gnu::noinline, gnu::cold]] bool MakeResolveTargetLocked(std::unique_ptr<HostTexture> &slot, u32 texture_va, plume::RenderFormat format,
                                               RenderScale scale, bool depth, const TextureFetch &fetch, const u32 (&desc)[6],
                                               uint32_t cover_pixels) {
  // blur-nx (2026-11-10, port 76; its key 212: blur_renut_resolve_keep_dest): a single-sampled resolve of part of an
  // existing destination (the same header, size and scale) made from another format keeps it: the console converts into
  // the destination's format and leaves the rest. Blur's 1x1 2_10_10_10 resolve into the corner of its 640x360 half-float
  // image, every frame before the image's own resolve, made the image again (empty) for the pass that reads last
  // frame's. A resolve of the whole destination still makes it again in its source's format.
  const bool keep_other_format =
      slot && !depth && cover_pixels != 0 && slot->render_target && slot->texture && slot->host_format != format &&
      std::memcmp(slot->desc, desc, sizeof(desc)) == 0 && slot->scale == scale &&
      slot->alloc_width == scale.Size(slot->width) && slot->alloc_height == scale.Size(slot->height) &&
      cover_pixels < slot->width * slot->height && slot->dimension == TextureDimension::Tex2D && !slot->stacked &&
      ConvertibleResolveFormat(format) && ConvertibleResolveFormat(slot->host_format) &&
      banjo::renut_gpu::ResolveKeepDestOn();
  if (keep_other_format) {
    static uint32_t logged = 0;
    if (logged++ < 8)
      RGPU_INFO("[renut] resolve of {} pixels (format {}) into {:08X} ({}x{} format {}) keeps it and converts "
                "(blur_renut_resolve_keep_dest)", cover_pixels, u32(format), texture_va, slot->width, slot->height,
                u32(slot->host_format));
  } else if (slot && !depth && cover_pixels != 0 && slot->render_target && slot->host_format != format &&
             cover_pixels < slot->width * slot->height) {
    static uint32_t logged = 0;  // why a partial resolve of another format still made it again
    if (logged++ < 8)
      RGPU_INFO("[renut] resolve of {} pixels (format {}) into {:08X} ({}x{} format {}) makes it again: desc {} scale "
                "{} formats {}/{}", cover_pixels, u32(format), texture_va, slot->width, slot->height,
                u32(slot->host_format), std::memcmp(slot->desc, desc, sizeof(desc)) == 0 ? "same" : "differs",
                slot->scale == scale ? "same" : "differs", ConvertibleResolveFormat(format),
                ConvertibleResolveFormat(slot->host_format));
  }
  // banjo-nx (2026-10-28, night_gpu5, dynamic resolution steps): a destination of a settable code made at another
  // height of it (render/surfaces.cpp CodeForHeightLocked) is made again: its size is the old height's.
  // renut-ultimate (2026-11-13, sasrt-nx's resolve project R2, sasrt_gpu_words_probe_kept): what a destination made
  // again at the same address and host format knew about its depth words (banjo_renut_depth_words_lazy) goes to the new
  // one: its readers do not change with the scale. Before, each remake started the 300-resolve words probe again.
  static std::atomic<int8_t> probe_kept_slot{0};  // port 1178
  const bool probe_kept =
      ::rex::LatchedFlag(probe_kept_slot, [] { return bool(REXCVAR_GET(sasrt_gpu_words_probe_kept)); });
  bool carry_words = false, carried_wanted = false;
  uint32_t carried_probe = 0;
  std::unique_ptr<HostTexture> carry_from;  // sasrt-nx (2026-11-21, sasrt_resolve_remake_carry; port 257)
  // Port 972 (spacemarine-nx): a destination that would be made again for its host format alone is parked, and the parked
  // one of the new format (if any) taken back: the remake's conditions below are then false for it.
  const bool alt_eligible =
      slot && AltResolveEligible(AltResolveOn(), depth, keep_other_format, slot->render_target, slot->texture != nullptr,
                                 slot->words != nullptr, std::memcmp(slot->desc, desc, sizeof(desc)) == 0,
                                 slot->host_format != format, slot->scale == scale,
                                 slot->alloc_width == scale.Size(slot->width) &&
                                     slot->alloc_height == scale.Size(slot->height));
  // Port 1066 (clos2-nx, 2026-12-26, renut_resolve_alt_scale): or for its scale alone.
  static const bool colour_carried = REXCVAR_GET(sasrt_resolve_remake_carry) >= 2;
  const bool alt_scale =
      slot && AltResolveScaleEligible(AltResolveScaleOn(), depth, colour_carried, slot->render_target, slot->texture != nullptr,
                                      slot->words != nullptr, std::memcmp(slot->desc, desc, sizeof(desc)) == 0,
                                      slot->host_format != format, slot->scale == scale,
                                      slot->alloc_width == scale.Size(slot->width) &&
                                          slot->alloc_height == scale.Size(slot->height));
  if (alt_eligible || alt_scale)
    TakeAltResolveLocked(texture_va, format, scale, desc, slot);
  {  // blur-nx (2026-11-17, audit #5): the reason a destination is made (ResolveRemakeReport)
    uint32_t why = 0;
    if (!slot)
      why = 1;
    else if (!keep_other_format) {
      if (!slot->render_target)
        why = 2;
      else if (std::memcmp(slot->desc, desc, sizeof(desc)) != 0)
        why = 3;
      else if (!slot->texture)
        why = 4;
      else if (slot->host_format != format)
        why = 5;
      else if (slot->scale != scale)
        why = 6;
      else if (slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))
        why = 7;
    }
    if (why)
      g_rt_made[why].fetch_add(1, std::memory_order_relaxed);
  }
  if (slot && !keep_other_format && (!slot->render_target || std::memcmp(slot->desc, desc, sizeof(desc)) != 0 ||
               !slot->texture || slot->host_format != format || slot->scale != scale ||
               slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    if (probe_kept && slot->host_format == format) {
      carry_words = true;
      carried_wanted = slot->words_wanted;
      carried_probe = slot->words_probe;
    }
    // sasrt-nx (2026-11-21, sasrt_resolve_remake_carry; port 257): made again for its scale or size alone: its image is
    // kept until the new one has its content.
    static std::atomic<int64_t> carry_mode_slot{std::numeric_limits<int64_t>::min()};  // port 1178
    const int32_t carry_mode =
        ::rex::LatchedInt(carry_mode_slot, [] { return REXCVAR_GET(sasrt_resolve_remake_carry); });
    if (carry_mode > 0 && (depth || carry_mode >= 2) && slot->render_target && slot->texture &&
        slot->host_format == format && std::memcmp(slot->desc, desc, sizeof(desc)) == 0 && slot->resolves > 0 &&
        slot->dimension == TextureDimension::Tex2D && !slot->stacked && slot->mip_levels == 1 &&
        slot->extra_levels == 0)
      carry_from = std::move(slot);
    if (slot) {
      if ((alt_eligible && slot->host_format != format) || AltResolveScaleMayPark(alt_scale, slot->used_frame, g_frame))
        ParkAltResolveLocked(texture_va, slot);  // port 972, port 1066 (slot is null after)
      else {
        Retire(*slot);
        slot.reset();
      }
    }
  }
  if (!slot) {
    slot = std::make_unique<HostTexture>();
    slot->guest_va = texture_va;
    std::memcpy(slot->desc, desc, sizeof(desc));
    // Port 1172: an 8-bit destination keeps one component of the target, and no red and blue to exchange.
    static std::atomic<int8_t> one_byte_on_slot{0};  // port 1178
    const bool one_byte_on =
        ::rex::LatchedFlag(one_byte_on_slot, [] { return bool(REXCVAR_GET(renut_resolve_a8_alpha)); });
    const ResolveComponent component =
        one_byte_on && !depth ? ResolveComponentOf(u32(fetch.Format()), fetch.Swizzle()) : ResolveComponent{};
    slot->view_x_source = component.x;
    if (component.one_byte) {
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[renut] resolve destination {:08X} (one byte a texel, swizzle {:03X}) reads its target's {} "
                  "(renut_resolve_a8_alpha)", texture_va, u32(fetch.Swizzle()),
                  component.x == 3 ? "alpha" : component.x == 2 ? "blue" : "red");
    }
    // A depth destination has one component, which the swizzle places.
    if (!Create(*slot, fetch, true, format, !depth && !component.one_byte && (fetch.Swizzle() & 7) != 0, scale,
                !depth)) {
      RGPU_ERROR("Resolve destination {:08X}: {}x{} target creation failed", texture_va,
                 slot->width, slot->height);
      Retire(*slot);
      if (carry_from)  // sasrt-nx (2026-11-21; port 257)
        Retire(*carry_from);
      return false;
    }
    if (carry_words) {  // renut-ultimate (2026-11-13, sasrt-nx's R2)
      slot->words_wanted = carried_wanted;
      slot->words_probe = carried_probe;
      static uint64_t kept_n = 0;
      if (const uint64_t n = ++kept_n; n <= 4 || (n & (n - 1)) == 0)
        RGPU_INFO("[renut] resolve destination {:08X} made again kept its depth words state (wanted {}, probe {}; {} "
                  "so far, sasrt_gpu_words_probe_kept)", texture_va, carried_wanted, carried_probe, n);
    }
    // A new render target has no defined content, and D3D12 wants it
    // discarded (or cleared) before a resolve or copy writes part of it.
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      TransitionTextureLocked(slot.get(), plume::RenderTextureLayout::COLOR_WRITE);
      cmd->discardTexture(slot->texture.get());
    }
    // sasrt-nx (2026-11-21, sasrt_resolve_remake_carry; port 257): the old image's content into it, then the old one
    // retired.
    if (carry_from) {
      const bool carried = SasrtCarryResolveContentLocked(carry_from.get(), slot.get());
      ++(carried ? g_resolve_carried : g_resolve_carry_failed);
      const uint64_t n = g_resolve_carried + g_resolve_carry_failed;
      if (n <= 8 || (n & (n - 1)) == 0)
        RGPU_INFO("[renut] resolve destination {:08X} ({}x{}, {}) made again at {}x{}: its content {} ({} carried, {} "
                  "not, so far; sasrt_resolve_remake_carry)", texture_va, slot->width, slot->height,
                  depth ? "depth" : "colour", slot->alloc_width, slot->alloc_height,
                  carried ? "drawn into the new image" : "NOT carried", g_resolve_carried, g_resolve_carry_failed);
      if (carried)
        slot->resolves = carry_from->resolves,  // it holds what they wrote
            slot->resolved_area = carry_from->resolved_area, slot->resolve_interval = carry_from->resolve_interval;  // port 1320
      Retire(*carry_from);
      carry_from.reset();
    }
  }
  return true;
}

// renut_memo_check: a destination taken as asked (ResolveTarget) through MakeResolveTargetLocked too, which must leave it as it is,
// and the page tables' order. False: made again there, and it failed.
[[gnu::noinline, gnu::cold]] bool CheckResolveTargetLocked(std::unique_ptr<HostTexture> &slot, u32 texture_va, plume::RenderFormat format,
                                                           RenderScale scale, bool depth, const TextureFetch &fetch, const u32 (&desc)[6],
                                                           uint32_t cover_pixels) {
  if (!MemoMark() || !MemoCheckDue(kMemoResolve))
    return true;
  const bool pages = g_resolve_targets.sound() && g_depth_words.sound();
  MemoCompare(kMemoPages, pages, texture_va, g_resolve_targets.size(), g_depth_words.size());
  if (slot->host_format != format)
    return true;  // kept in its own format and converted into (blur_renut_resolve_keep_dest): MakeResolveTargetLocked said so
  const HostTexture *const t = slot.get();
  const plume::RenderTexture *const image = slot->texture.get();
  const bool made = MakeResolveTargetLocked(slot, texture_va, format, scale, depth, fetch, desc, cover_pixels);
  MemoCompare(kMemoResolve, made && slot.get() == t && slot->texture.get() == image, texture_va, MemoWord(t),
              MemoWord(slot.get()));
  if (made)
    slot->gpu_written = true;  // (as ResolveTarget has set it)
  return made;
}
// What two keys, both off, want of each resolve's destination: one test for both (ResolveLockReadbackOn's alone before).
inline bool ResolveTargetExtrasOn() {
  static std::atomic<int8_t> on_slot{0};
  return ::rex::LatchedFlag(on_slot, [] { return ResolveLockReadbackOn() || MemoMark() != 0; });
}

// GetResolveTextureLocked; 'header_fetch', where given, receives the header's fetch constant. (Port 1434: the arguments in the
// order of GetResolveTextureLocked's, which is a jump here then: it kept a fetch constant of its own for nobody.)
HostTexture *ResolveTarget(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                           const d3d::TextureFetchConstant *header_format, uint32_t cover_pixels, bool depth,
                           TextureFetch *header_fetch) {
  // banjo-nx (2026-10-19, render-thread proposal 3): no unconditional g_texture_epoch bump: Create and Retire bump it,
  // and so does a resolve target entry that changes (below).
  if (!texture_va)
    return nullptr;
  if (!header_format) {
    const auto *header = GuestPtr<const d3d::BaseTexture>(texture_va);
    if (!header)
      return nullptr;
    header_format = &header->Format;
  }
  // Port 1624: where it went last frame (KeptResolveDest, textures.h).
  const u32 kind = ResolveDestKind(format, scale, depth);
  HostTexture *const was = banjo::renut_gpu::g_ab_off_plain != 1124 ? KeptResolveDestLocked(texture_va, kind, header_format) : nullptr;
  if (was && !ResolveTargetExtrasOn()) [[likely]] {
    if (header_fetch)
      *header_fetch = TextureFetch::FromHeader(*header_format);
    NoteResolveDestLocked(*was);
    return was;
  }
  CountPass(kPassDestsWhole);
  const TextureFetch fetch = TextureFetch::FromHeader(*header_format);
  if (header_fetch)
    *header_fetch = fetch;
  if (!fetch.IsTexture())
    return nullptr;
  u32 desc[6];
  MaskedDesc(fetch, desc);

  auto &slot = TextureSlot(texture_va);
  const bool as_asked = slot && slot->render_target && slot->texture && slot->host_format == format && slot->scale == scale &&
                        slot->alloc_width == scale.Size(slot->width) && slot->alloc_height == scale.Size(slot->height) &&
                        std::memcmp(slot->desc, desc, sizeof(desc)) == 0;
  if (was && MemoMark()) [[unlikely]]
    MemoCompare(kMemoResolve, as_asked && slot.get() == was, texture_va, MemoWord(was), MemoWord(slot.get()));
  if (!as_asked && !MakeResolveTargetLocked(slot, texture_va, format, scale, depth, fetch, desc, cover_pixels)) [[unlikely]]
    return nullptr;
  slot->gpu_written = true;
  if (ResolveTargetExtrasOn()) [[unlikely]] {
    NoteResolvedTextureVa(texture_va);  // port 618 (f3_resolve_lock_readback; nothing while it is off)
    if (!CheckResolveTargetLocked(slot, texture_va, format, scale, depth, fetch, desc, cover_pixels))
      return nullptr;
  }
  NoteResolveDestLocked(*slot);
  HostTexture *&entry = g_resolve_targets[fetch.BasePage()];
  if (entry != slot.get()) [[unlikely]] {
    static std::atomic<int8_t> keep_previous_slot{0};  // port 1178
    const bool keep_previous =
        ::rex::LatchedFlag(keep_previous_slot, [] { return bool(REXCVAR_GET(sasrt_resolve_alias_previous)); });
    if (keep_previous && entry) {  // sasrt-nx (2026-11-20, sasrt_resolve_alias_previous; port 257)
      auto &p = g_resolve_targets_previous[fetch.BasePage()];
      if (p[0] != entry) {
        p[1] = p[0] == slot.get() ? p[1] : p[0];
        p[0] = entry;
      }
      if (p[1] == slot.get() || p[1] == p[0])
        p[1] = nullptr;
    }
    entry = slot.get();
    ++g_texture_epoch;  // banjo-nx (2026-10-19, render-thread proposal 3): ResolvedAlias's answer changes
    ResolvePageChangedLocked(fetch.BasePage());  // port 1624
    BumpTexturePage(fetch.BasePage());  // banjo-nx (2026-10-27)
  }
  if (as_asked) [[likely]] {  // (one made or kept in another format is asked for once more)
    KeptResolveDest &kept = KeptResolveDestAt(texture_va, kind);
    g_kept_resolve_dest_pages[&kept - g_kept_resolve_dests] = fetch.BasePage();
    kept.va = texture_va;
    kept.kind = kind;
    std::memcpy(kept.header, header_format, sizeof(kept.header));
    kept.dest = slot.get();
    kept.epoch = g_texture_table_epoch;
  }
  return slot.get();
}

// Port 2024 (juiced2-nx, EN07Z, 2026-12-28; render/resolve_memory_rule.h): a resolve destination the CPU has written over since is let
// go, one the game's heap has moved goes along.
REXCVAR_DEFINE_BOOL(renut_rewritten_resolves, true, "Renut",
                    "A texture a resolve wrote (16 KB to 4 MB) is made from guest memory again once the CPU has written every page "
                    "of it since, as the 360's GPU reads it (Juiced 2 puts a portrait where a car's picture was resolved). false: it "
                    "shows the resolve until the game releases the texture or resolves into it again")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_moved_resolves, true, "Renut",
                    "A resolved texture the game moves in memory (a new address in its header, its bytes copied there) keeps what "
                    "was resolved, which only the GPU has. false: it is made from the copied bytes, which are older than the resolve")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
enum : uint8_t { kRestRewritten = 1, kRestMoved = 2 };
uint8_t RestingResolvesOn() {
  static const uint8_t on = !banjo::renut_gpu::StoreCardsOn()  // (what was written is not known without them)
                                ? 0
                                : (REXCVAR_GET(renut_rewritten_resolves) ? kRestRewritten : 0) |
                                      (REXCVAR_GET(renut_moved_resolves) ? kRestMoved : 0);
  return on;
}
// A plain 2D colour destination.
bool RestKindTaken(const HostTexture &t) {
  return t.texture && t.gpu_written && t.render_target && t.base_page && t.dimension == TextureDimension::Tex2D && !t.stacked && !t.words &&
         !(t.guest_va & 3u);
}
std::unordered_map<u32, uint32_t> g_rest_drops;  // by header address
uint64_t g_rest_dropped = 0, g_rest_moved = 0;

// Once a frame: kRestVisits destinations looked at in turn.
[[gnu::noinline]] void LookAfterRestingResolvesLocked() {
  const uint8_t on = RestingResolvesOn();
  if (!on)
    return;
  static uint32_t at = 0;
  for (uint32_t visit = 0; visit < kRestVisits; ++visit) {
    HostTexture *const *entry = g_resolve_targets.next(at);
    if (!entry)
      return;
    HostTexture *const t = *entry;
    if (!t || !t->gpu_written)
      continue;
    const RestStep step = NextRestStep(g_frame, t->checked_frame, t->rest.resolved);
    if (step == RestStep::Live || !RestKindTaken(*t))
      continue;
    TextureFetch fetch;
    std::memcpy(fetch.dword, t->desc, sizeof(t->desc));
    KnowGuestExtent(fetch, *t);
    if (!RestSizeTaken(t->sample_sizes[0]) || t->sample_pages[0] != t->base_page)
      continue;
    const auto *const memory = GuestPhysicalPtr<const u8>(t->base_page << 12);
    if (step == RestStep::Note) {
      // The cards were taken at its last resolve: what was written since is known. Else it was resolved often until now, and written
      // before or after the last one cannot be told apart: written from now on.
      const bool exact = t->rest.taken == t->checked_frame;
      const bool clean = GuestRangeCardsClean(memory, t->sample_sizes[0], t->rest.interval);
      if (!clean && !exact)
        t->rest.interval = CardsInterval() + 1;
      t->rest.resolved = t->checked_frame;
      t->rest.hash = clean && (on & kRestMoved) ? SampleHash(fetch, *t) : 0;
      if (clean || !exact)
        continue;
    }
    if (!(on & kRestRewritten) || GuestRangeCardsClean(memory, t->sample_sizes[0], t->rest.interval) ||
        !GuestRangeRewritten(memory, t->sample_sizes[0], t->rest.interval) || ResolvesCopiedBackAt(t->base_page))
      continue;
    const u32 texture_va = t->guest_va;
    // Its header names another address already: the game has moved it and put something else here. Only the page is let go; the
    // header's next bind follows it (FollowMovedResolveLocked).
    TextureFetch header;
    u32 header_desc[6];
    if (on & kRestMoved && TextureHeaderNow(texture_va, header)) {
      MaskedDesc(header, header_desc);
      if (SameButAddress(t->desc, header_desc)) {
        const u32 page = t->base_page;
        UnlinkResolvePointersLocked(*t);
        ++g_texture_epoch;
        BumpTexturePage(page);
        return;
      }
    }
    if (g_rest_drops.size() >= 1024 && !g_rest_drops.contains(texture_va))
      continue;
    if (uint32_t &drops = g_rest_drops[texture_va]; drops >= kRestMostDrops)
      continue;
    else
      ++drops;
    if (const uint64_t n = ++g_rest_dropped; n <= 16 || (n & (n - 1)) == 0)
      RGPU_INFO("[renut] resolve destination {:08X} ({}x{} format {}, page {:05X}) let go: the CPU has written all of its memory since "
                "({} so far, renut_rewritten_resolves)", texture_va, t->width, t->height, u32(t->guest_format), t->base_page, n);
    ReleaseHostTextureLocked(texture_va, false);  // ('t' is gone, and with it the table's entry)
    return;
  }
}

// At a resolve that may be the last for a while (NoteResolveDestLocked): the store cards of the memory taken, so that what the CPU
// writes from here on is known. Another resolve of the same frame takes them again.
}  // namespace
[[gnu::noinline]] void BeginResolveRestLocked(HostTexture &dest, uint64_t was) {
  if (!RestingResolvesOn() || (was == dest.checked_frame && dest.rest.taken != was) || !RestKindTaken(dest))
    return;
  TextureFetch fetch;
  std::memcpy(fetch.dword, dest.desc, sizeof(dest.desc));
  KnowGuestExtent(fetch, dest);
  if (!RestSizeTaken(dest.sample_sizes[0]) || dest.sample_pages[0] != dest.base_page)
    return;
  GuestRangeCardsClean(GuestPhysicalPtr<const u8>(dest.base_page << 12), dest.sample_sizes[0], UINT64_MAX);
  dest.rest.taken = dest.checked_frame;
  dest.rest.resolved = UINT64_MAX;
  dest.rest.interval = CardsInterval() + 1;
}
namespace {

// 'texture_va' describes other memory than its host texture was made for ('desc'). True: that is a resolve destination at rest, the same
// texture but for its address, and the game has copied the bytes that lay under it to the new one: it has moved, and the host texture
// goes along (it is the new page's destination, whatever was resolved there before).
[[gnu::noinline]] bool FollowMovedResolveLocked(u32 texture_va, const TextureFetch &fetch, const u32 (&desc)[6]) {
  if (!(RestingResolvesOn() & kRestMoved) || (texture_va & 3u))
    return false;
  HostTexture *const own = FindHostTextureLocked(texture_va);
  if (!own || !own->gpu_written || own->rest.resolved != own->checked_frame || !own->rest.hash || !SameButAddress(own->desc, desc) ||
      !RestKindTaken(*own))
    return false;
  uint32_t pages[2], sizes[2];
  TextureGuestExtent(fetch, pages, sizes);
  if (pages[0] != fetch.BasePage() || !pages[0] || !RestSizeTaken(sizes[0]) ||
      !GuestRangeRewritten(GuestPhysicalPtr<const u8>(pages[0] << 12), sizes[0], own->rest.interval) ||
      SampleHashOf(pages, sizes) != own->rest.hash)
    return false;
  if (const uint64_t n = ++g_rest_moved; n <= 16 || (n & (n - 1)) == 0)
    RGPU_INFO("[renut] resolve destination {:08X} ({}x{} format {}) moved from page {:05X} to {:05X}, its content with it ({} so far, "
              "renut_moved_resolves)", texture_va, own->width, own->height, u32(own->guest_format), own->base_page, pages[0], n);
  UnlinkResolvePointersLocked(*own);  // the old page's
  BumpTextureBindings(*own);
  std::memcpy(own->desc, desc, sizeof(desc));
  own->base_page = pages[0];
  std::memcpy(own->sample_pages, pages, sizeof(pages));
  std::memcpy(own->sample_sizes, sizes, sizeof(sizes));
  own->sample_known = true;
  own->resolve_signature = 0;
  own->rest.interval = CardsInterval() + 1;
  g_resolve_targets[pages[0]] = own;
  ++g_texture_epoch;
  ResolvePageChangedLocked(pages[0]);
  BumpTexturePage(pages[0]);
  return true;
}

} // namespace

namespace {

// Marks the host textures of the resources unlocked since the last call.
// Unlocks of anything else (vertex buffers, textures never bound) are dropped.
[[gnu::noinline]] void ApplyUnlocksSlowLocked() {
  static std::vector<u32> unlocked;  // port 1433: its memory is kept (the renderer's lock is held)
  unlocked.clear();
  {
    std::lock_guard lock(g_unlocked_mutex);
    g_unlocked_any.store(false, std::memory_order_relaxed);
    unlocked.swap(g_unlocked);
  }
  for (u32 va : unlocked) {
    auto it = g_textures.find(va);
    if (it != g_textures.end() && it->second) {
      HostTexture &t = *it->second;
      t.unlocked = true;
      t.unlock_frame = g_frame;
      t.lock_driven = true;
      if (UnlockRecheckOn() && t.checked_frame == g_frame && !t.gpu_written)
        g_recheck.push_back(va);  // port 1095
    }
  }
}
[[gnu::always_inline]] inline void ApplyUnlocksLocked() {
  if (g_unlocked_any.load(std::memory_order_acquire)) [[unlikely]]
    ApplyUnlocksSlowLocked();
}

// Linear textures are the CPU-written ones. The GPU reads them when it
// executes, after the CPU is done with the frame, so an upload reads memory
// as it is at submission; reading at the draw can catch writes still in
// progress. Only bytes that changed are worth uploading: converting the font
// cache every frame cost more than anything else in Present, and hashing its
// 7 MB every frame still cost more than half a millisecond. How a texture
// changes decides how it is checked, once per frame it is bound:
// - Lock-driven: the game writes it between a Lock and D3D::UnlockResource
//   (the font cache, sub_82BEB798). An unlock uploads; the content is watched
//   for kUnlockWatchFrames after one, and checked every kLinearVerifyFrames
//   for a write that went around the unlock (which ends lock-driven).
// - Dynamic: changed at kDynamicChanges checks in a row (the XMV logo movies,
//   whose decoder writes without a Lock and may still be writing at the
//   draw). Uploaded every frame; checked every kLinearVerifyFrames for having
//   stopped changing.
// - Otherwise the content is hashed at every check.
// A write after the check shows the next frame.

// renut-ultimate (2026-11-16, port 145; tw2de_nx's UploadDirtyRowsLocked of 2026-11-13, banjo_renut_dynamic_texture_rows):
// the rows of a dynamic linear texture whose pages were written since its last upload read them, uploaded alone (read
// at the next kick's flush, as a whole deferred upload is). The cards of its extent were just taken (ExtentClean said
// written), so each page's serial says whether it was written since. False: nothing recorded, the caller uploads it
// whole (a texture with levels, a 3D, stacked, tiled or block-compressed one, one under 16 rows, or most of it written).
uint64_t g_row_uploads[3] = {};  // [0] row uploads, [1] rows sent, [2] rows the whole uploads would have sent
bool UploadDirtyBlockRowsLocked(HostTexture &t, const TextureFetch &fetch) {
  if (!banjo::renut_gpu::StoreCardsOn() || banjo::renut_gpu::StoreCardsVerifyOn() || !t.uploaded ||
      t.read_interval == UINT64_MAX || !t.texture)
    return false;
  if (t.depth != 1 || t.stacked || fetch.Tiled() || fetch.Dimension() != TextureDimension::Tex2D ||
      t.info.decoded_blocks || t.info.host == plume::RenderFormat::UNKNOWN ||
      t.alloc_width != t.width || t.alloc_height != t.height)
    return false;
  u32 block_width = 0, block_height = 0;
  FormatBlockSize(fetch.Format(), block_width, block_height);
  const uint32_t bs = t.info.block_size;
  if (block_width != bs || block_height != bs)
    return false;
  const uint32_t base_blocks_h = (t.height + bs - 1) / bs;
  if (base_blocks_h < 16)
    return false;

  constexpr uint32_t kMaxCopies = 48;
  struct DirtyCopy {
    uint32_t level = 0;
    uint32_t b0 = 0;
    uint32_t b1 = 0;
    uint32_t blocks_w = 0;
    uint32_t row_pitch = 0;
    TextureLevelLayout layout{};
    uint64_t base_pa = 0;
  };
  DirtyCopy copies[kMaxCopies];
  uint32_t copy_count = 0;
  uint64_t total_dirty_blocks = 0;
  uint64_t total_all_blocks = 0;

  auto collect_level = [&](uint32_t level, bool check_pages) -> bool {
    const uint32_t w = std::max(1u, t.width >> level);
    const uint32_t h = std::max(1u, t.height >> level);
    const uint32_t blocks_w = (w + bs - 1) / bs;
    const uint32_t blocks_h = (h + bs - 1) / bs;
    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    if (!layout.page)
      return true;
    if (level == 0 && (layout.in_tail || layout.pitch_texels < w))
      return false;
    const uint32_t pitch_blocks = layout.pitch_texels / block_width;
    if (!pitch_blocks)
      return false;
    const uint32_t pitch_bytes = pitch_blocks * t.info.guest_block_bytes;
    const uint64_t base_pa = (uint64_t(layout.page) << 12) + layout.offset;
    const uint32_t row_bytes = blocks_w * t.info.host_block_bytes;
    const uint32_t row_pitch = (row_bytes + 255u) / 256u * 256u;
    total_all_blocks += blocks_h;

    if (!check_pages || layout.in_tail || blocks_h < 32) {
      const uint64_t span = std::max<uint64_t>(
          layout.slice_bytes, uint64_t(layout.tail_y_blocks + blocks_h) * pitch_bytes);
      const uint64_t page0 = base_pa & ~4095ull;
      const uint64_t page1 = (base_pa + span + 4095ull) & ~4095ull;
      if (page1 > page0 &&
          GuestRangeCardsClean(GuestPhysicalPtr<const u8>(u32(page0)), u32(page1 - page0), t.read_interval))
        return true;
      if (level == 0)
        return false;
      if (copy_count == kMaxCopies)
        return false;
      copies[copy_count++] = {level, 0, blocks_h, blocks_w, row_pitch, layout, base_pa};
      total_dirty_blocks += blocks_h;
      return true;
    }

    const uint32_t first_copy = copy_count;
    uint32_t level_dirty_blocks = 0;
    const uint32_t first_page = u32(base_pa >> 12);
    const uint32_t last_page = u32((base_pa + uint64_t(blocks_h) * pitch_bytes - 1) >> 12);
    for (uint32_t page = first_page; page <= last_page; ++page) {
      if (GuestRangeCardsClean(GuestPhysicalPtr<const u8>(page << 12), 4096, t.read_interval))
        continue;
      const uint64_t p0 = uint64_t(page) << 12;
      const uint64_t p1 = p0 + 4096;
      const uint32_t y0 = p0 > base_pa ? u32((p0 - base_pa) / pitch_bytes) : 0;
      const uint32_t y1 = u32(std::min<uint64_t>(blocks_h, (p1 - base_pa + pitch_bytes - 1) / pitch_bytes));
      if (y1 <= y0)
        continue;
      if (copy_count > first_copy && y0 <= copies[copy_count - 1].b1 + 8) {
        if (y1 > copies[copy_count - 1].b1) {
          level_dirty_blocks += y1 - std::max(y0, copies[copy_count - 1].b1);
          copies[copy_count - 1].b1 = y1;
        }
        continue;
      }
      if (copy_count == kMaxCopies)
        return false;
      copies[copy_count++] = {level, y0, y1, blocks_w, row_pitch, layout, base_pa};
      level_dirty_blocks += y1 - y0;
    }
    if (level == 0 && uint64_t(level_dirty_blocks) * 4 > uint64_t(blocks_h) * 3)
      return false;
    if (level > 0 && copy_count > first_copy &&
        (uint64_t(level_dirty_blocks) * 4 > uint64_t(blocks_h) * 3 || (copy_count - first_copy) > 6)) {
      copy_count = first_copy + 1;
      copies[first_copy] = {level, 0, blocks_h, blocks_w, row_pitch, layout, base_pa};
      total_dirty_blocks += blocks_h;
    } else {
      total_dirty_blocks += level_dirty_blocks;
    }
    return true;
  };

  if (!collect_level(0, true))
    return false;
  if (t.mip_levels > 1) {
    KnowGuestExtent(fetch, t);
    const bool mips_clean =
        t.sample_pages[1] && t.sample_sizes[1] &&
        GuestRangeCardsClean(GuestPhysicalPtr<const u8>(t.sample_pages[1] << 12), t.sample_sizes[1], t.read_interval);
    if (!mips_clean) {
      for (uint32_t level = 1; level < t.mip_levels; ++level) {
        if (!collect_level(level, true))
          return false;
      }
    }
  }
  if (!copy_count) {
    t.read_interval = CardsInterval();
    return true;
  }

  // Port 920 hardening: every run lies inside its level (a copy past the level's allocated height would wrap below).
  for (uint32_t i = 0; i < copy_count; ++i) {
    const DirtyCopy &c = copies[i];
    const uint32_t level_alloc_h = std::max(1u, t.alloc_height >> c.level);
    if (c.b1 <= c.b0 || c.b0 * bs >= level_alloc_h || c.blocks_w == 0 || c.row_pitch == 0)
      return false;
  }
  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  UploadAllocation staging[kMaxCopies];
  for (uint32_t i = 0; i < copy_count; ++i) {
    const uint32_t n = copies[i].b1 - copies[i].b0;
    staging[i] = s.uploads[s.frame].Allocate(uint64_t(copies[i].row_pitch) * n, 512);
    if (!staging[i])
      return false;  // nothing recorded yet
  }
  // This interval, not the next kick's (which is when the rows are read, and what a whole upload records): the rows
  // left out were only seen clean now. A page written after this and found by another check before the kick (its
  // cards taken in this interval) counts as written at this texture's next check.
  t.read_interval = CardsInterval();
  t.resolve_signature = 0;
  static const uint32_t kProfileLabel = gpu_profile::Label("texture uploads");
  gpu_profile::Mark(s, kProfileLabel);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  t.layout = plume::RenderTextureLayout::COPY_DEST;
  for (uint32_t i = 0; i < copy_count; ++i) {
    const DirtyCopy &c = copies[i];
    const uint32_t n = c.b1 - c.b0;
    LevelSource src;
    src.pitch_blocks = c.layout.pitch_texels / block_width;
    src.height_blocks = c.layout.height / block_height;
    src.x_blocks = c.layout.tail_x_blocks;
    src.y_blocks = c.layout.tail_y_blocks + c.b0;
    src.z_offset = c.layout.tail_z;
    src.base = GuestPhysicalPtr<const uint8_t>(u32(c.base_pa));
    PendTextureFill(
        {t.info, fetch, src, c.blocks_w, n, 1, static_cast<uint8_t *>(staging[i].cpu), c.row_pitch, c.row_pitch * n});
    const uint32_t dst_y = c.b0 * bs;
    const uint32_t level_alloc_w = std::max(1u, t.alloc_width >> c.level);
    const uint32_t level_alloc_h = std::max(1u, t.alloc_height >> c.level);
    const uint32_t copy_w = std::min(c.blocks_w * bs, level_alloc_w);
    const uint32_t copy_h = std::min(n * bs, level_alloc_h - dst_y);
    const uint32_t row_texels = c.row_pitch / t.info.host_block_bytes * bs;
    t.alpha_known = false;  // port 1547
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(t.texture.get(), c.level, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging[i].ref.ref, t.info.host, copy_w,
                                                                             copy_h, 1, row_texels, staging[i].ref.offset),
                           0, dst_y, 0, nullptr);
  }
  ++g_row_uploads[0];
  g_row_uploads[1] += total_dirty_blocks;
  g_row_uploads[2] += total_all_blocks;
  if ((g_row_uploads[0] & 0xFFFu) == 1)
    RGPU_INFO("[renut] banjo_renut_dynamic_texture_rows: {} row uploads so far, {} of {} block-rows sent",
              g_row_uploads[0], g_row_uploads[1], g_row_uploads[2]);
  return true;
}

bool UploadDirtyRowsLocked(HostTexture &t, const TextureFetch &fetch) {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_renut_dynamic_texture_rows)); });
  if (!on || !banjo::renut_gpu::StoreCardsOn() || banjo::renut_gpu::StoreCardsVerifyOn() || !t.uploaded ||
      t.read_interval == UINT64_MAX || !t.texture)
    return false;
  // port 920
  static std::atomic<int8_t> blocks_slot{0};  // port 1178
  const bool blocks =
      ::rex::LatchedFlag(blocks_slot, [] { return bool(REXCVAR_GET(banjo_renut_dynamic_texture_rows_blocks)); });
  if (blocks)
    return UploadDirtyBlockRowsLocked(t, fetch);
  if (t.mip_levels != 1 || t.depth != 1 || t.stacked || fetch.Tiled() || fetch.Dimension() != TextureDimension::Tex2D ||
      t.info.decoded_blocks || t.info.block_size != 1 || t.info.host == plume::RenderFormat::UNKNOWN ||
      t.height < 16 || t.alloc_width != t.width || t.alloc_height != t.height)
    return false;
  u32 block_width, block_height;
  FormatBlockSize(fetch.Format(), block_width, block_height);
  const TextureLevelLayout layout = GetTextureLevelLayout(fetch, 0);
  if (block_width != 1 || block_height != 1 || !layout.page || layout.in_tail || layout.pitch_texels < t.width)
    return false;
  const uint32_t pitch_bytes = layout.pitch_texels * t.info.guest_block_bytes;
  const uint64_t base = (uint64_t(layout.page) << 12) + layout.offset;
  const uint32_t rows = t.height;
  const uint32_t first_page = u32(base >> 12), last_page = u32((base + uint64_t(rows) * pitch_bytes - 1) >> 12);
  // The runs of rows over written pages; two runs fewer than 4 rows apart are one.
  struct Run {
    uint32_t y0, y1;
  };
  Run runs[16];
  uint32_t run_count = 0, dirty_rows = 0;
  for (uint32_t page = first_page; page <= last_page; ++page) {
    if (GuestRangeCardsClean(GuestPhysicalPtr<const u8>(page << 12), 4096, t.read_interval))
      continue;
    const uint64_t p0 = uint64_t(page) << 12, p1 = p0 + 4096;
    const uint32_t y0 = p0 > base ? u32((p0 - base) / pitch_bytes) : 0;
    const uint32_t y1 = u32(std::min<uint64_t>(rows, (p1 - base + pitch_bytes - 1) / pitch_bytes));
    if (y1 <= y0)
      continue;
    if (run_count && y0 <= runs[run_count - 1].y1 + 4) {
      if (y1 > runs[run_count - 1].y1) {
        dirty_rows += y1 - std::max(y0, runs[run_count - 1].y1);
        runs[run_count - 1].y1 = y1;
      }
      continue;
    }
    if (run_count == 16)
      return false;
    runs[run_count++] = {y0, y1};
    dirty_rows += y1 - y0;
  }
  if (!run_count || uint64_t(dirty_rows) * 4 > uint64_t(rows) * 3)
    return false;  // nothing found on the level's pages (the whole upload decides), or most of it written
  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  const uint32_t row_bytes = t.width * t.info.host_block_bytes;
  const uint32_t row_pitch = (row_bytes + 255u) / 256u * 256u;
  UploadAllocation staging[16];
  for (uint32_t i = 0; i < run_count; ++i) {
    staging[i] = s.uploads[s.frame].Allocate(uint64_t(row_pitch) * (runs[i].y1 - runs[i].y0), 512);
    if (!staging[i])
      return false;  // nothing recorded yet
  }
  // This interval, not the next kick's (which is when the rows are read, and what a whole upload records): the rows
  // left out were only seen clean now. A page written after this and found by another check before the kick (its
  // cards taken in this interval) counts as written at this texture's next check; the price is that the rows
  // uploaded now are uploaded once more then.
  t.read_interval = CardsInterval();
  t.resolve_signature = 0;
  static const uint32_t kProfileLabel = gpu_profile::Label("texture uploads");
  gpu_profile::Mark(s, kProfileLabel);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  t.layout = plume::RenderTextureLayout::COPY_DEST;
  const uint32_t row_texels = row_pitch / t.info.host_block_bytes;
  for (uint32_t i = 0; i < run_count; ++i) {
    const uint32_t n = runs[i].y1 - runs[i].y0;
    LevelSource src;
    src.pitch_blocks = layout.pitch_texels;
    src.height_blocks = layout.height;
    src.x_blocks = layout.tail_x_blocks;
    src.y_blocks = layout.tail_y_blocks + runs[i].y0;
    src.z_offset = layout.tail_z;
    src.base = GuestPhysicalPtr<const uint8_t>(u32(base));
    PendTextureFill({t.info, fetch, src, t.width, n, 1, static_cast<uint8_t *>(staging[i].cpu), row_pitch, row_pitch * n});
    t.alpha_known = false;  // port 1547
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(t.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging[i].ref.ref, t.info.host, t.width, n,
                                                                             1, row_texels, staging[i].ref.offset),
                           0, runs[i].y0, 0, nullptr);
  }
  ++g_row_uploads[0];
  g_row_uploads[1] += dirty_rows;
  g_row_uploads[2] += rows;
  if ((g_row_uploads[0] & 0x3FFF) == 1)
    RGPU_INFO("[renut] banjo_renut_dynamic_texture_rows: {} row uploads so far, {} of {} rows sent", g_row_uploads[0],
              g_row_uploads[1], g_row_uploads[2]);
  return true;
}

// Port 476 (renut_static_linear_textures): the steady linear textures' checks so far: by the samples, by the whole
// hash, and changes found (each sends its texture back to the whole hash every frame).
uint64_t g_steady_linear[3] = {};
constexpr uint32_t kSteadyChecks = 60;
constexpr uint64_t kSteadyWholeEvery = 16;

bool SteadyLinearOn() {
  if (banjo::renut_gpu::StoreCardsOn()) [[likely]]  // port 1433: the cards first (on by default: no key read)
    return false;
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_static_linear_textures)); });
}

// Port 1433 (host code round, 2026-12-27): the upload once (it was in line three times), and what only runs with the store
// cards off (port 476's steady textures) apart.
[[gnu::noinline]] void UploadLinearLocked(HostTexture &t, const TextureFetch &fetch, uint64_t hash) {
  t.content_hash = hash;
  t.uploaded = Upload(t, fetch, true);
}
// Port 1734 (memory round 3, 2026-12-27): render/unhashed_upload_rule.h.
REXCVAR_DEFINE_BOOL(renut_unhashed_uploads, true, "Renut",
                    "Renut's renderer: a CPU-written linear texture that is uploaded whatever its hash says (unlocked and "
                    "written, or another one at each of its last checks: movies, font caches) is not hashed first, nor once "
                    "more at the next check. Needs the store cards. The same pictures. In-run A/B 674 (with "
                    "renut_unlock_rows). false: hashed whole each time, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Off: exact only if everything that writes a locked texture marks its store cards. The guest's stores, the CRT hooks, file reads and
// resolves do; a host function of a port that fills a texture may not (docs/off-by-default.md, section 2).
REXCVAR_DEFINE_BOOL(renut_unlock_rows, false, "Renut",
                    "Renut's renderer (port 1735): a linear texture unlocked with some of its pages written goes up in the "
                    "rows on those pages, not whole (banjo_renut_dynamic_texture_rows' way, until now for textures that "
                    "change all the time only): a glyph into a font cache of several MB. The same texels where every writer "
                    "of the texture marks its store cards; what a host function wrote without a mark stays behind. Needs "
                    "renut_unhashed_uploads and banjo_renut_dynamic_texture_rows. Every 32nd such upload looks for bytes "
                    "that changed without a mark, and one found ends this way for the run, with a line in the log. "
                    "false: whole, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_unhashed_uploads[3] = {};  // [0] uploads without a hash, [1] of them by rows, [2] second hashes spared
bool UnhashedUploadsOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_unhashed_uploads)); }) &&
         banjo::renut_gpu::StoreCardsOn() && !banjo::renut_gpu::StoreCardsVerifyOn() &&
         banjo::renut_gpu::g_ab_off_plain != 674;
}
bool UnlockRowsOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_unlock_rows)); });
}
// Whether a page of it was written since its last check (its cards are read; asked again in this interval: the same).
[[gnu::always_inline]] inline bool LinearWritten(HostTexture &t, const TextureFetch &fetch) {
  KnowGuestExtent(fetch, t);
  return !ExtentClean(t, t.hash_interval);
}
// Its content is the upload's that last read it, by a new name, from the interval that upload read it in.
void NameUploadLocked(HostTexture &t) {
  static uint64_t names = 0;
  t.content_hash = t.last_hash = UnhashedName(++names);
  t.hash_interval = u32(t.read_interval);
  t.unhashed.WentUnhashed();
}
// Port 1735's own check: does everybody who writes these textures mark the cards? Every kRowsCheckEvery-th upload by rows the hash of
// each page of the texture's memory is compared with the one before. A page the cards call unwritten since then whose bytes are
// others was written by somebody who marks nothing: no upload goes by rows any more in this run, and every texture that may have
// gone up that way goes up whole at its next check. (Of the memory, not of the image: what the image missed is what changed here.)
constexpr uint32_t kRowsCheckEvery = 32;
struct UnlockRowsCheck {
  uint32_t pages[2] = {}, sizes[2] = {};  // the texture's extent
  uint32_t uploads = 0, interval = UINT32_MAX;
  std::vector<uint64_t> hashes;  // each page's, taken in 'interval'
};
UnlockRowsCheck g_unlock_rows_checks[8];
bool g_unlock_rows_hold = true;
[[gnu::noinline, gnu::cold]] void EndUnlockRowsLocked(uint32_t page, uint32_t lost) {
  g_unlock_rows_hold = false;
  RGPU_WARN("[cards] renut_unlock_rows is off for this run: {} pages of a locked texture changed without a store card, the last at "
            "physical {:08X}: a writer of guest memory that marks none. The textures go up whole again", lost, page << 12);
  for (auto &[va, o] : g_textures) {
    if (o && o->lock_driven && !o->gpu_written) {
      o->unhashed.rows_again = false;
      o->hash_interval = UINT32_MAX;  // hashed at its next check, which is not the upload's name: whole
      o->unlock_frame = g_frame;      // (and checked in the next frames)
    }
  }
}
[[gnu::noinline]] bool UnlockRowsHoldLocked(const HostTexture &t) {
  if (!g_unlock_rows_hold)
    return false;
  static uint32_t next = 0;
  UnlockRowsCheck *c = nullptr;
  for (UnlockRowsCheck &e : g_unlock_rows_checks)
    if (!std::memcmp(e.pages, t.sample_pages, sizeof(e.pages)) && !std::memcmp(e.sizes, t.sample_sizes, sizeof(e.sizes)))
      c = &e;
  if (!c) {
    c = &g_unlock_rows_checks[next++ % std::size(g_unlock_rows_checks)];
    *c = {};
    std::memcpy(c->pages, t.sample_pages, sizeof(c->pages));
    std::memcpy(c->sizes, t.sample_sizes, sizeof(c->sizes));
  }
  if (c->uploads++ % kRowsCheckEvery)
    return true;
  const bool compare = c->interval != UINT32_MAX;
  uint32_t lost = 0, lost_page = 0;
  size_t k = 0;
  for (uint32_t i = 0; i < 2; ++i) {
    for (uint32_t at = 0; c->pages[i] && at < c->sizes[i]; at += 4096, ++k) {
      const auto *bytes = GuestPhysicalPtr<const u8>((c->pages[i] << 12) + at);
      const uint32_t size = std::min<uint32_t>(4096, c->sizes[i] - at);
      // (the card first, then the bytes: a store under way counts as written in this interval, and so for the next look)
      const bool unwritten = GuestRangeCardsClean(bytes, size, c->interval);
      const uint64_t hash = banjo::renut_gpu::ContentHash64(bytes, size);
      if (k == c->hashes.size())
        c->hashes.push_back(hash);
      if (compare && unwritten && hash != c->hashes[k]) {
        ++lost;
        lost_page = c->pages[i] + (at >> 12);
      }
      c->hashes[k] = hash;
    }
  }
  c->interval = u32(CardsInterval());
  if (lost)
    EndUnlockRowsLocked(lost_page, lost);
  return lost == 0;
}
// The texture goes up without a hash (LinearWritten said so); 'rows': only what was written, if that is little.
[[gnu::noinline]] void UploadUnhashedLocked(HostTexture &t, const TextureFetch &fetch, bool rows) {
  WaitStreamReadsLocked(t);
  const bool again = t.unhashed.rows_again;
  const bool by_rows = rows && UnlockRowsHoldLocked(t) && UploadDirtyRowsLocked(t, fetch);
  if (!by_rows)
    t.uploaded = Upload(t, fetch, true);
  // (rows are read in this interval, as far as anyone may rely on it: their pages count as written at the next check, where
  // they go up once more; then in a later interval than the pages were found in)
  t.unhashed.rows_again = by_rows && (t.unlocked || !again);
  NameUploadLocked(t);
  g_unhashed_uploads[1] += by_rows;
  const uint64_t n = ++g_unhashed_uploads[0];
  if ((n & (n - 1)) == 0 && n >= 64) [[unlikely]]
    RGPU_INFO("[renut] renut_unhashed_uploads: {} uploads of linear textures without a hash, {} of them by their written "
              "rows, {} second hashes spared", n, g_unhashed_uploads[1], g_unhashed_uploads[2]);
}
// A check of a linear texture with written pages. True: answered without a hash, 'changed' says whether it went up.
[[gnu::noinline]] bool CheckWrittenLinearLocked(HostTexture &t, const TextureFetch &fetch, uint64_t &hash, bool &changed) {
  const bool echo = t.uploaded && ExtentClean(t, u32(t.read_interval));
  if (t.unhashed.Due()) {
    changed = !echo;
    if (echo) {
      NameUploadLocked(t);
      ++g_unhashed_uploads[2];
    } else {
      UploadUnhashedLocked(t, fetch, false);
    }
    return true;
  }
  hash = HashAgain(fetch, t, false, true);
  t.unhashed.Hashed(hash != t.content_hash, echo);
  return false;
}

// A linear texture neither locked nor changing all the time, its whole hash taken: uploaded when it changed.
[[gnu::always_inline]] inline bool LinearChangedLocked(HostTexture &t, const TextureFetch &fetch) {
  uint64_t hash = 0;
  if (UnhashedUploadsOn() && LinearWritten(t, fetch)) {  // port 1734
    bool changed = false;
    if (CheckWrittenLinearLocked(t, fetch, hash, changed)) {
      t.changes = changed ? t.changes + 1 : 0;
      t.dynamic = t.changes >= kDynamicChanges;
      if (changed)
        t.verified_frame = g_frame;
      return changed;
    }
  } else {
    hash = CheckedHash(fetch, t, false);
  }
  if (hash == t.content_hash) [[likely]] {
    t.changes = 0;
    return false;
  }
  UploadLinearLocked(t, fetch, hash);
  t.dynamic = ++t.changes >= kDynamicChanges;
  t.verified_frame = g_frame;
  if (t.linear_steady)
    ++g_steady_linear[2];
  t.linear_steady = false;  // port 476
  t.steady_checks = 0;
  return true;
}
[[gnu::noinline, gnu::cold]] void RefreshSteadyLinearLocked(HostTexture &t, const TextureFetch &fetch) {
  // Port 476: a steady texture's frames between its whole checks: the sampled hash only.
  const bool steady = t.linear_steady;
  bool sampled_same = false;
  if (steady && ((g_frame + (t.guest_va >> 12)) % kSteadyWholeEvery) != 0) {
    sampled_same = SampleHash(fetch, t) == t.steady_sample_hash;
    if (sampled_same) {
      ++g_steady_linear[0];
    } else {
      t.linear_steady = false;  // changed where the samples read: the whole hash below, and every frame again
      t.steady_checks = 0;
      ++g_steady_linear[2];
    }
  } else if (steady) {
    ++g_steady_linear[1];
  }
  if (!sampled_same && !LinearChangedLocked(t, fetch) && !t.linear_steady && ++t.steady_checks >= kSteadyChecks) {
    t.linear_steady = true;  // port 476
    t.steady_sample_hash = SampleHash(fetch, t);
  }
  const uint64_t n = g_steady_linear[0] + g_steady_linear[1];
  if (steady && (n & (n - 1)) == 0 && n >= 4096)
    RGPU_INFO("[renut] renut_static_linear_textures: {} checks of steady linear textures by their samples, {} by "
              "their whole hash, {} changes found",
              g_steady_linear[0], g_steady_linear[1], g_steady_linear[2]);
}
void RefreshLinearLocked(HostTexture &t, const TextureFetch &fetch) {
  ApplyUnlocksLocked();
  const bool verify_due = g_frame - t.verified_frame >= kLinearVerifyFrames;
  // banjo-nx (2026-10-19, render-thread proposal 1): every hash through CheckedHash (the cards).
  if (!t.uploaded) {
    UploadLinearLocked(t, fetch, CheckedHash(fetch, t, false));
    t.verified_frame = g_frame;
  } else if (t.lock_driven) {
    const bool watched = g_frame - t.unlock_frame < kUnlockWatchFrames;
    if ((t.unlocked || t.unhashed.rows_again) && UnhashedUploadsOn() && LinearWritten(t, fetch)) {  // ports 1734, 1735
      UploadUnhashedLocked(t, fetch, UnlockRowsOn());
    } else if (t.unlocked) {
      UploadLinearLocked(t, fetch, CheckedHash(fetch, t, false));
    } else if (watched || verify_due || LockTexturesAlwaysChecked()) {  // port 397: LockTexturesAlwaysChecked
      const uint64_t hash = CheckedHash(fetch, t, false);
      if (hash != t.content_hash) {
        UploadLinearLocked(t, fetch, hash);
        t.lock_driven = watched;
      }
      if (verify_due)
        t.verified_frame = g_frame;
    }
  } else if (t.dynamic) {
    if (verify_due) {
      const uint64_t hash = CheckedHash(fetch, t, false);
      t.dynamic = hash != t.content_hash;
      t.changes = 0;
      t.content_hash = hash;
      t.verified_frame = g_frame;
    }
    // banjo-nx (2026-10-19, render-thread proposal 1): not uploaded again while the cards prove no page written since
    // the last upload read it (the GPU's copy holds those bytes).
    KnowGuestExtent(fetch, t);
    if (banjo::renut_gpu::StoreCardsOn() && !banjo::renut_gpu::StoreCardsVerifyOn() &&
        ExtentClean(t, u32(t.read_interval))) {
      banjo::renut_gpu::CountTextureCards(uint64_t(t.sample_sizes[0]) + t.sample_sizes[1], 2);
    } else if (!UploadDirtyRowsLocked(t, fetch)) {  // port 145 (banjo_renut_dynamic_texture_rows)
      t.uploaded = Upload(t, fetch, true);
    }
  } else if (SteadyLinearOn()) [[unlikely]] {
    RefreshSteadyLinearLocked(t, fetch);
  } else {
    LinearChangedLocked(t, fetch);
  }
  t.unlocked = false;
}

// The backstop (kEvictPressureSlots, kEvictMemoryShare): with the bindless
// table filling up or video memory near its budget, the host textures idle
// for a while go.
// Port 168 (from fnxf_xiii, its note of 2026-11-05; banjo_renut_texture_park): parked host textures. fnxf_xiii's run
// 8b92fd2c: in play the game re-described 30-35 textures at their addresses and then brought the content back, and the
// renderer uploaded it again (35 uploads of 36.7 MB in 69 ms in one frame, 22 of 33 MB in 43 ms in another, all content
// a host texture had already, at the same address). A host texture replaced at its address by another description now
// waits here; when that address asks for an upload whose layout and content hash are a parked one's, that one is taken
// back instead. The same content check as the cache's own. Only textures from guest memory (none a resolve or the GPU
// wrote, none that changes all the time). At most kParkCount / kParkBytes (the oldest go first past them); all go when
// the GPU memory or the bindless table runs low (EvictColdTexturesLocked, EvictIdleTexturesLocked).
uint64_t HostTextureBytes(const HostTexture &t);  // further down
namespace {
uint64_t ParkContentKey(const u32 desc[6], uint64_t hash) {
  const u32 words[5] = {desc[0], desc[1] & 0xFFFu, desc[2], desc[5] & 0xFFFu, desc[3]};
  return XXH3_64bits_withSeed(words, sizeof(words), hash);
}
struct ParkedTexture {
  u32 va = 0;
  uint64_t key = 0, bytes = 0;
  std::unique_ptr<HostTexture> t;
};
constexpr size_t kParkCount = 64;
constexpr uint64_t kParkBytes = 96ull << 20;
std::vector<ParkedTexture> g_parked;
uint64_t g_parked_bytes = 0;
uint64_t g_parked_taken = 0, g_parked_taken_bytes = 0;

bool ParkOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_renut_texture_park)); });
  return on;
}

bool Parkable(const HostTexture &t) {
  return ParkOn() && t.texture && t.uploaded && t.content_hash && !t.gpu_written && !t.render_target && !t.words &&
         !t.dynamic && !t.lock_driven && !t.zero_levels;
}

void UnparkAtLocked(size_t i, bool retire) {
  if (retire && g_parked[i].t)
    Retire(*g_parked[i].t);
  g_parked_bytes -= g_parked[i].bytes;
  g_parked.erase(g_parked.begin() + std::ptrdiff_t(i));
}

// 'slot' leaves its address (empty after). Requires Parkable(*slot).
void ParkLocked(u32 va, std::unique_ptr<HostTexture> &slot) {
  ++g_texture_epoch;  // as Retire does: bound sets made with it are made again
  ResolveDestGoesLocked(*slot);  // port 1624
  BumpTextureBindings(*slot);
  DepthHandOverForgetLocked(*slot);
  ParkedTexture p;
  p.va = va;
  p.key = ParkContentKey(slot->desc, slot->content_hash);
  p.bytes = HostTextureBytes(*slot);
  p.t = std::move(slot);
  g_parked_bytes += p.bytes;
  g_parked.push_back(std::move(p));
  while (!g_parked.empty() && (g_parked.size() > kParkCount || g_parked_bytes > kParkBytes))
    UnparkAtLocked(0, true);  // the oldest first
}

// The parked texture of 'va' with this layout and content, put back in 'slot' (whose texture is parked or retired).
bool TakeParkedLocked(u32 va, std::unique_ptr<HostTexture> &slot, const u32 desc[6], uint64_t hash) {
  if (g_parked.empty() || !slot)
    return false;
  const uint64_t key = ParkContentKey(desc, hash);
  for (size_t i = g_parked.size(); i-- > 0;) {
    ParkedTexture &p = g_parked[i];
    if (p.va != va || p.key != key || !p.t || p.t->scale != slot->scale ||
        std::memcmp(p.t->desc, desc, 6 * sizeof(u32)) != 0)
      continue;
    std::unique_ptr<HostTexture> back = std::move(p.t);
    const uint64_t bytes = p.bytes;
    UnparkAtLocked(i, false);
    HostTexture &now = *slot;
    // The content check's state is the texture's now (the cards' interval of the hash just taken).
    back->last_hash = now.last_hash;
    back->hash_interval = now.hash_interval;
    back->content_hash = hash;
    back->uploaded = true;
    back->checked_frame = g_frame;
    back->used_frame = g_frame;
    if (Parkable(now)) {
      ParkLocked(va, slot);
    } else {
      Retire(now);
      slot.reset();
    }
    slot = std::move(back);
    ++g_texture_epoch;
    BumpTextureBindings(*slot);
    ++g_parked_taken;
    g_parked_taken_bytes += bytes;
    if ((g_parked_taken & (g_parked_taken - 1)) == 0)
      RGPU_INFO("[park] {} parked textures taken back ({} MB not uploaded again; banjo_renut_texture_park)",
                g_parked_taken, g_parked_taken_bytes >> 20);
    return true;
  }
  return false;
}
}  // namespace

void DropParkedTexturesLocked() {
  while (!g_parked.empty())
    UnparkAtLocked(g_parked.size() - 1, true);
  DrainAltResolveLocked();  // port 972
}

// Port 599 (BigTheftNX-4 beta 1, Theft4-NX's U46 TX1): with the bindless table three quarters full (and memory fine)
// every texture not bound for kColdFrames / kEvictIdleFrames went at once: Theft4's U45 console session released
// 4,972 / 5,005 / 4,509 / 5,253 host textures in four bursts ~4 minutes apart, and those back in view were made again
// from guest memory on the render thread (hitches). With the key only the least recently bound go, as many as bring the
// table down to five eighths (the next check sees the slots given back); BigTheftNX-4's runs then released ~1,050 at a
// time. Memory pressure keeps the old rule (every one): there memory, not the table, is short.
REXCVAR_DEFINE_BOOL(renut_texture_evict_lru, true, "Renut",
                    "With the bindless texture table three quarters full, release the least recently bound idle host "
                    "textures only, down to five eighths of the table, instead of every idle one at once (Theft4-NX: "
                    "~5,000 a time, made again on the render thread when back in view). false: all of them, as before");
namespace {
constexpr uint32_t kEvictTargetSlots = kTextureDescriptorCount * 5 / 8;
// Keeps in 'list' only the least recently bound entries, as many as bring the table to kEvictTargetSlots (one at least).
[[gnu::cold]] void KeepOldestForTable(std::vector<u32> &list) {
  static std::atomic<int8_t> lru_slot{0};  // port 1178
  const bool lru = ::rex::LatchedFlag(lru_slot, [] { return bool(REXCVAR_GET(renut_texture_evict_lru)); });
  if (!lru || list.empty())
    return;
  const uint32_t in_use = Video::TextureSlotsInUseLocked();
  const size_t need = in_use > kEvictTargetSlots ? size_t(in_use - kEvictTargetSlots) : 1;
  if (list.size() <= need)
    return;
  std::vector<std::pair<uint64_t, u32>> aged;  // (the frame it was last bound in, its address): one lookup each
  aged.reserve(list.size());
  for (u32 va : list) {
    const auto it = g_textures.find(va);
    aged.emplace_back(it != g_textures.end() && it->second ? it->second->used_frame : 0, va);
  }
  std::nth_element(aged.begin(), aged.begin() + std::ptrdiff_t(need), aged.end());
  list.resize(need);
  for (size_t i = 0; i < need; ++i)
    list[i] = aged[i].second;
}
}  // namespace
// Port 1322 (PES18-NX, JohnJames29, 2026-12-27: its pes18_release_written_back_frames, for low memory only): nothing released a
// texture a resolve wrote (banjo_renut_keep_gpu_written), also when its content was out of date. Each visit to PES 2018's match
// menu left some 13 destinations more; after eight visits 143 of them held 384 MB, the match's load ran out of memory and the
// target its kits are drawn into could not be made. While memory is short the ones that hold nothing of their own go with the
// other cold textures.
REXCVAR_DEFINE_BOOL(renut_release_replaced_resolves, true, "Renut",
                    "While GPU memory is short, a resolve destination not used for 120 frames is released when a later resolve of the "
                    "same address into another texture covers it, or its content was copied back to guest memory: bound again, it "
                    "shows what the memory holds, as on the 360. false: kept (banjo_renut_keep_gpu_written)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool ReplacedResolveLocked(const HostTexture &t) {
  static const bool on = REXCVAR_GET(renut_release_replaced_resolves), previous = REXCVAR_GET(sasrt_resolve_alias_previous);
  if (!on || previous || !t.texture || !t.render_target || !t.base_page || t.words || t.stacked || t.has_stacked_alias ||
      g_frame - t.used_frame < 120)
    return false;
  const auto bytes = [](const HostTexture &h) {
    return uint64_t(h.width) * h.height * std::max(h.depth, 1u) * FormatBitsPerPixel(h.guest_format) / 8;
  };
  HostTexture *const *const newer = g_resolve_targets.find(t.base_page);
  const bool other = newer && *newer && *newer != &t;
  return ResolveReplaced(bytes(t), other ? bytes(**newer) : 0, t.copied_back);
}

[[gnu::cold]] void EvictIdleTexturesLocked() {
  const bool slots = Video::TextureSlotsInUseLocked() >= kEvictPressureSlots;
  GpuMemoryUsage memory;
  // sasrt-nx (2026-11-09 night, sasrt_texture_long_idle_frames; port 58, off): with the budget and the table fine, the
  // textures no draw bound for that long still go
  static const uint64_t long_idle = uint64_t(std::max(0, int(REXCVAR_GET(sasrt_texture_long_idle_frames))));
  bool long_only = false;
  if (!slots) {
    memory = QueryGpuMemory(State().device.get());
    if (!memory.valid || !memory.local_budget ||
        double(memory.local_used) < double(memory.local_budget) * kEvictMemoryShare) {
      if (!long_idle)
        return;
      long_only = true;
    }
  }
  if (!long_only)
    DropParkedTexturesLocked();  // port 168: memory or slots short: the parked textures go first
  std::vector<u32> idle;
  const bool keep_gpu_written = banjo::renut_gpu::KeepGpuWritten();  // banjo-nx
  for (const auto &[va, t] : g_textures) {
    if (t && t->gpu_written && keep_gpu_written) {
      if (!slots && !long_only && ReplacedResolveLocked(*t))  // port 1322
        idle.push_back(va);
      continue;  // banjo-nx: only the GPU has its content (banjo_renut_keep_gpu_written)
    }
    uint64_t limit = t && t->gpu_written ? kEvictIdleGpuFrames : kEvictIdleFrames;
    if (long_only)
      limit = std::max(limit, long_idle);  // port 58
    if (!t || g_frame - t->used_frame >= limit)
      idle.push_back(va);
  }
  if (slots)
    KeepOldestForTable(idle);  // port 599 (renut_texture_evict_lru): the table only (memory: every one)
  for (u32 va : idle) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_idle);  // blur-nx (2026-11-17, audit #5)
    ReleaseHostTextureLocked(va, false);  // port 1078: its resolved levels may be in use
  }
  if (!long_only)
    EvictLevelTexturesLocked(kEvictIdleGpuFrames);  // port 1078
  if (long_only) {
    static uint32_t long_logged = 0;
    if (!idle.empty() && long_logged++ < 32)
      RGPU_INFO("[renut] {} host textures no draw bound for {} frames released (sasrt_texture_long_idle_frames)",
                idle.size(), long_idle);
  } else if (slots) {
    RGPU_WARN("Textures: bindless table nearly full; {} idle host textures released ({} of {} "
              "slots in use)",
              idle.size(), Video::TextureSlotsInUseLocked(), kTextureDescriptorCount);
  } else if (!idle.empty()) {
    RGPU_WARN("Textures: video memory near its budget ({} of {} MB); {} idle host textures "
              "released",
              memory.local_used >> 20, memory.local_budget >> 20, idle.size());
  }
}

// banjo-nx (2026-10-17): banjo_renut_memory_policy (banjo_renut_tuning.h). Every kColdCheckFrames frames, with less
// than banjo_renut_textures_reserve_mb left of the GPU memory budget (the driver's, VK_EXT_memory_budget: real
// footprints) or the bindless table three quarters full, the cold host textures go: not bound for kColdFrames frames
// (sa2-nx's kFramesNoUsageForDrop), so no command list still to run reads them (2 frames in flight; a slot given back
// is reused only once its frame has finished, DrainSlot) and a texture in use is never re-uploaded over and over. A
// released texture is made again from guest memory when bound, as it was made the first time. Never one the GPU wrote
// (banjo_renut_keep_gpu_written). If every texture is warm nothing goes: better a larger cache than thrash. Renut's
// backstop above stays (85 % of the budget, 600 frames), sized for a PC's video memory.
constexpr uint64_t kColdCheckFrames = 32;
constexpr uint64_t kColdFrames = 120;
// banjo-nx (2026-10-22): with less than half the reserve left the check comes every second of wall time whatever the
// frame rate (the town's load ran at 0.5-4 fps on the console: 32 frames were 8-60 s, and the heap ran out first), and
// a texture is cold after kColdFramesUrgent frames (still more than the 2 frames in flight).
constexpr uint64_t kColdFramesUrgent = 8;
bool g_memory_pressure = false;  // the last check found less than the reserve left

// Port 506 (dmc_devil-nx v1.0.1, 546fed5; dmc_upload_ring_reclaim): 'force', from ReclaimUploadMemoryLocked when an
// upload chunk could not be made: the parked, pooled and cold textures go whatever the budget says (cold after
// kColdFramesUrgent frames). Without force: as before.
[[gnu::cold]] void EvictColdTexturesLocked(uint64_t reserve, bool force = false) {
  const bool slots = Video::TextureSlotsInUseLocked() >= kEvictPressureSlots;
  uint64_t left = 0, used = 0, budget = 0;
  bool low = false;
  if (!slots) {
    const GpuMemoryUsage memory = QueryGpuMemory(State().device.get());
    if (memory.valid) {
      // The device-local heaps where there are any (a PC's video memory); otherwise the shared ones.
      const bool local = memory.local_budget != 0;
      budget = local ? memory.local_budget : memory.shared_budget;
      used = local ? memory.local_used : memory.shared_used;
      left = budget > used ? budget - used : 0;
    } else if (!force) {
      return;
    }
    if (!force && !budget)
      return;
    // sasrt-nx (2026-11-09, sasrt_memory_governor; port 58): while the heap and the GPU region are low, too (the budget
    // is the driver's figure, the governor's is what a block or an allocation can still have)
    low = banjo::renut_gpu::MemoryLow();
    g_memory_pressure = force || left < reserve || low;
    if (!force && left >= reserve && !low)
      return;
    DropParkedTexturesLocked();  // port 168: the parked textures first
    // renut-ultimate (2026-11-17, port 148): blur_renut_texture_pool's kept images first (Video::DropTexturePoolLocked).
    if (const size_t pooled = Video::DropTexturePoolLocked()) {
      static uint32_t pool_logged = 0;
      if (pool_logged++ < 8)
        RGPU_WARN("Textures: memory short (banjo_renut_memory_policy): {} pooled render-target images released "
                  "(blur_renut_texture_pool)", pooled);
    }
  }
  const uint64_t cold_frames =
      !slots && (force || left < reserve / 2 || (low && banjo::renut_gpu::MemoryCritical())) ? kColdFramesUrgent
                                                                                              : kColdFrames;
  const bool keep_gpu_written = banjo::renut_gpu::KeepGpuWritten();
  std::vector<u32> cold;
  for (const auto &[va, t] : g_textures) {
    if (t && t->gpu_written && keep_gpu_written) {
      if (!slots && ReplacedResolveLocked(*t))  // port 1322
        cold.push_back(va);
      continue;
    }
    const uint64_t limit = t && t->gpu_written ? kEvictIdleGpuFrames : cold_frames;
    if (!t || g_frame - t->used_frame >= limit)
      cold.push_back(va);
  }
  if (slots && !force)
    KeepOldestForTable(cold);  // port 599: the table only (slots is false whenever memory decided; force: every one)
  for (u32 va : cold) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_cold);  // blur-nx (2026-11-17, audit #5)
    ReleaseHostTextureLocked(va, false);  // port 1078: its resolved levels may be in use
  }
  EvictLevelTexturesLocked(kEvictIdleGpuFrames);  // port 1078
  banjo::renut_gpu::CountReserveEviction(cold.size());
  static uint32_t logged = 0;
  if (!cold.empty() && logged++ < 32) {
    if (slots) {
      RGPU_WARN("Textures: bindless table three quarters full (banjo_renut_memory_policy); {} cold host textures "
                "released ({} of {} slots in use)",
                cold.size(), Video::TextureSlotsInUseLocked(), kTextureDescriptorCount);
    } else if (low && left >= reserve) {
      RGPU_WARN("Textures: {} MB free in the heap and GPU region (sasrt_memory_governor); {} cold host textures "
                "released", banjo::renut_gpu::g_heap_free_mb.load(std::memory_order_relaxed), cold.size());
    } else {
      RGPU_WARN("Textures: {} MB of the GPU memory budget left ({} of {} MB used), under the {} MB reserve "
                "(banjo_renut_memory_policy); {} cold host textures released",
                left >> 20, used >> 20, budget >> 20, reserve >> 20, cold.size());
    }
  }
}

} // namespace

// (g_texture_frame, which is g_frame read inline by TextureFrameLocked, g_texture_epoch, g_layout_epoch and g_depth_epoch:
// render/draw_epochs.h since port 1600)
KeptResolveDest g_kept_resolve_dests[1u << kKeptResolveDestBits];
u32 g_kept_resolve_dest_pages[1u << kKeptResolveDestBits];

void AdvanceTextureFrameLocked() {
  ++g_frame;
  g_texture_frame = g_frame;
  g_texture_epoch_filter.NextFrame();  // port 1613
  frame_objects::NextFrame();  // port 1563
  g_recheck.clear();  // port 1095: the new frame's first checks see them
  if (g_frame % 600 == 0) [[unlikely]]
    ReportPageHashes();  // tabletennis-nx (2026-12-29)
  ApplyUnlocksLocked();
  CheckLevelTexturesLocked();  // port 1078
  LookAfterRestingResolvesLocked();  // port 2024
  if (g_frame % kEvictCheckFrames == 0)
    EvictIdleTexturesLocked();
  // banjo-nx: banjo_renut_memory_policy. Every kColdCheckFrames frames, and under pressure every second.
  if (const uint64_t reserve = banjo::renut_gpu::TextureReserveBytes(); reserve) {
    static std::chrono::steady_clock::time_point last;
    bool due = g_frame % kColdCheckFrames == 0;
    if (!due && g_memory_pressure) {
      const auto now = std::chrono::steady_clock::now();
      due = now - last >= std::chrono::seconds(1);
    }
    if (due) {
      last = std::chrono::steady_clock::now();
      EvictColdTexturesLocked(reserve);
    }
  }
}

// Port 506 (dmc_upload_ring_reclaim): an upload chunk could not be made: cold, parked and pooled textures released
// whatever the budget says, then deko3d's empty image chunks and the region's free top given back, so the next try finds
// room.
void ReclaimUploadMemoryLocked() {
  static uint32_t logged = 0;
  if (logged < 8 || (logged & (logged - 1)) == 0)
    RGPU_WARN("Upload ring: an upload chunk could not be made: textures released and GPU memory given back "
              "(dmc_upload_ring_reclaim; {} so far)", logged + 1);
  ++logged;
  EvictColdTexturesLocked(banjo::renut_gpu::TextureReserveBytes(), true);
#if defined(PLUME_DEKO3D)
  plume::Deko3DReleaseEmptyImageChunks();
  plume::Deko3DRegionGiveBack();
#endif
}

void ReleaseHostTexturesInMemoryLocked(u32 physical, u32 size) {
  if (!size)
    return;
  const u32 first_page = (physical & 0x1FFFFFFFu) >> 12;
  const u32 end_page = first_page + ((size + 0xFFFu) >> 12);
  auto inside = [&](u32 page) { return page >= first_page && page < end_page; };
  std::vector<u32> gone;
  for (const auto &[va, t] : g_textures) {
    if (!t)
      continue;
    const u32 base_page = t->desc[1] >> 12;
    const u32 mip_page = t->desc[5] >> 12;
    if (inside(base_page) || (mip_page && inside(mip_page)))
      gone.push_back(va);
  }
  for (u32 va : gone) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_memory);  // blur-nx (2026-11-17, audit #5)
    ReleaseHostTextureLocked(va);
  }
  // Port 1078: and the resolved levels of textures no longer in the table.
  DropLevelTexturesLocked([&](const LevelTexture &e) {
    const u32 mip_page = e.desc[5] >> 12;
    return inside(e.desc[1] >> 12) || (mip_page && inside(mip_page));
  });
}

// blur-nx (2026-11-17, the Renut audit's #4 and #5): the 10 s line (banjo_renut_tuning.cpp); atomics only.
std::string ResolveRemakeReport() {
  uint64_t made[8];
  uint64_t total = 0;
  for (int i = 1; i < 8; ++i)
    total += made[i] = g_rt_made[i].exchange(0, std::memory_order_relaxed);
  const uint64_t by_memory = g_rt_released_memory.exchange(0, std::memory_order_relaxed);
  const uint64_t by_idle = g_rt_released_idle.exchange(0, std::memory_order_relaxed);
  const uint64_t by_cold = g_rt_released_cold.exchange(0, std::memory_order_relaxed);
  std::string pool = Video::TexturePoolReportLocked();
  if (!total && pool.empty())
    return {};
  return fmt::format("resolve destinations made: {} (none at the address {}, a texture there {}, another fetch "
                     "description {}, no image {}, another host format {}, another scale {}, another size {}); target "
                     "textures released: {} with their memory, {} idle, {} cold{}{}",
                     total, made[1], made[2], made[3], made[4], made[5], made[6], made[7], by_memory, by_idle, by_cold,
                     pool.empty() ? "" : "; ", pool);
}

void NoteTextureLockRange(u32 resource, u32 guest_address, u32 size, bool read_only) {
  if (!size || !LockWholeHash())
    return;
  // The physical address of any of its views; the 0xE0000000 view is a page ahead (the store cards' 0xE0000 + page - 1).
  const uint32_t first = guest_address >= 0xE0000000u ? guest_address - 0xE0000000u + 0x1000u : guest_address & 0x1FFFFFFFu;
  const uint64_t serial = g_lock_serial.fetch_add(1, std::memory_order_acq_rel) + 1;
  LockRange &r = g_lock_ranges[serial & 63];
  r.serial.store(0, std::memory_order_relaxed);
  r.first.store(first, std::memory_order_relaxed);
  r.end.store(first + size, std::memory_order_relaxed);
  r.resource.store(resource, std::memory_order_relaxed);
  r.read_only.store(read_only ? 1u : 0u, std::memory_order_relaxed);  // port 1078
  r.serial.store(serial, std::memory_order_release);
}

void NoteTextureUnlockRange(u32 resource) {
  if (!LockWholeHash())
    return;
  uint64_t best = 0;
  uint32_t first = 0, end = 0, read_only = 0;
  for (const LockRange &r : g_lock_ranges) {
    const uint64_t serial = r.serial.load(std::memory_order_acquire);
    if (serial > best && r.resource.load(std::memory_order_relaxed) == resource) {
      best = serial;
      first = r.first.load(std::memory_order_relaxed);
      end = r.end.load(std::memory_order_relaxed);
      read_only = r.read_only.load(std::memory_order_relaxed);
    }
  }
  if (best && end > first)
    NoteTextureLockRange(resource, first, end - first, read_only != 0);
}

void NoteTextureUnlocked(u32 resource_va, bool lock_range) {
  if (lock_range)  // port 459: only a texture's or surface's lock has a range (LockResource)
    NoteTextureUnlockRange(resource_va);  // port 407
  {
    std::lock_guard lock(g_unlocked_mutex);
    g_unlocked.push_back(resource_va);
    g_unlocked_any.store(true, std::memory_order_release);  // port 1433
  }
  if (lock_range && UnlockRecheckOn())  // port 1095: a texture's or a surface's (after the list has it)
    g_unlock_notes.notes.fetch_add(1, std::memory_order_release);
}

// Port 1095 (renut_unlock_recheck): textures.h RecheckUnlockedLocked, before a draw. The texture stays the one it is (its
// slot, its image); only its bytes are looked at and uploaded again when they changed. A texture whose header no longer
// describes what its image was made for waits for its next bind, and so does everything when no command list can be opened
// (an upload without one reads address 0: the peer's crash).
UnlockNotes g_unlock_notes;
void RecheckUnlockedTexturesLocked() {
  ApplyUnlocksLocked();
  if (g_recheck.empty())
    return;
  if (!Video::EnsureCommandListLocked()) {
    g_recheck.clear();
    return;
  }
  static std::vector<u32> list;
  list.clear();
  list.swap(g_recheck);
  static uint64_t budget_frame = 0, looked_bytes = 0, looked = 0, uploaded = 0, left = 0;
  if (budget_frame != g_frame) {
    budget_frame = g_frame;
    looked_bytes = 0;
  }
  for (size_t i = 0; i < list.size(); ++i) {
    if (std::find(list.begin(), list.begin() + std::ptrdiff_t(i), list[i]) != list.begin() + std::ptrdiff_t(i))
      continue;
    const auto it = g_textures.find(list[i]);
    const auto *header = GuestPtr<const d3d::BaseTexture>(list[i]);
    if (it == g_textures.end() || !it->second || !it->second->texture || !header)
      continue;
    HostTexture &t = *it->second;
    const TextureFetch fetch = TextureFetch::FromHeader(header->Format);
    if (!fetch.IsTexture() || t.gpu_written || t.checked_frame != g_frame)
      continue;
    u32 desc[6];
    MaskedDesc(fetch, desc);
    KnowGuestExtent(fetch, t);
    const uint64_t bytes = uint64_t(t.sample_sizes[0]) + t.sample_sizes[1];
    if (!SameData(desc, t.desc) || looked_bytes + bytes > kRecheckBytes) {
      ++left;
      continue;
    }
    looked_bytes += bytes;
    ++looked;
    const bool tiled = fetch.Tiled();
    const uint64_t hash = CheckedHash(fetch, t, tiled);
    if (!t.uploaded || hash != t.content_hash) {
      t.content_hash = hash;
      t.uploaded = Upload(t, fetch, !tiled);  // (a linear one is read at the kick, as RefreshLinearLocked's)
      TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
      ++uploaded;
    }
    t.unlocked = false;
    if ((looked & (looked - 1)) == 0)
      RGPU_INFO("[renut] renut_unlock_recheck: {} textures checked again within a frame, {} had changed, {} left for the "
                "next frame (this one {:08X}, {}x{})", looked, uploaded, left, list[i], t.width, t.height);
  }
}

// (port 1437: apart from the test, which is all most calls are: one for each submission)
void FlushTextureFillsNowLocked() {
  for (const PendingFill &f : g_pending_fills) {
    ReadLevelParallel(f.info, f.fetch, f.src, f.blocks_w, f.blocks_h, f.depth, f.dst, f.row_pitch,
                      f.slice_pitch);  // port 171
  }
  g_pending_fills.clear();
  g_pass_state.texture_fills = false;
}

// Port 618 (f3-nx v1.0.1, YottaImoto/F3NX 5c276b60, its textures.cpp; f3_resolve_lock_readback, off): the header
// addresses of the textures a resolve has written, for the game thread's lock check without the renderer's lock
// (d3d/hooks/resource.cpp: a lock of one reads its texels back first): resolved_va_table.h's lock-free table.
REXCVAR_DEFINE_BOOL(f3_resolve_lock_readback, false, "Renut",
                    "A CPU lock of a texture a resolve has written reads the resolved image back into guest memory "
                    "first, where the game reads it (Fallout 3's save thumbnails; f3-nx). Off: an early form was seen "
                    "with objects floating after autosaves in Fallout 3, and the read waits for the GPU")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 2023 (juiced2-nx, EN07Z, 2026-12-28): Juiced 2 resolves a portrait through one header and locks its memory through another, of
// another format. The table's second use: the pages the noted headers name (as an address, page << 12).
REXCVAR_DEFINE_BOOL(renut_resolve_lock_by_memory, true, "Renut",
                    "With f3_resolve_lock_readback: a lock through any header of the memory reads the resolve back (an 8_8_8_8 one of at "
                    "most 1 MB), what the resolves wrote and not where the CPU has written since, in the layout of the header it was "
                    "resolved through. false: only a lock of the resolved texture itself, and all of it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
thumbnail::ResolvedVaTable<1024> g_resolved_vas, g_resolved_memory;
}  // namespace
bool ResolveLockReadbackOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(f3_resolve_lock_readback)); });
  return on;
}
bool ResolveLockByMemoryOn() {  // port 2023
  static const bool on = REXCVAR_GET(renut_resolve_lock_by_memory);
  return on;
}
[[gnu::noinline, gnu::cold]] static void NoteResolvedVaOn(u32 texture_va) {  // (port 1437)
  g_resolved_vas.Note(texture_va);
  if (!ResolveLockByMemoryOn() || !texture_va || (texture_va & 3u))
    return;
  if (const auto *header = GuestPtr<const d3d::BaseTexture>(texture_va))
    if (const TextureFetch fetch = TextureFetch::FromHeader(header->Format); fetch.IsTexture())
      g_resolved_memory.Note(fetch.BasePage() << 12);
}
void NoteResolvedTextureVa(u32 texture_va) {
  if (ResolveLockReadbackOn()) [[unlikely]]
    NoteResolvedVaOn(texture_va);
}
bool MaybeResolvedTextureVa(u32 texture_va) { return ResolveLockReadbackOn() && g_resolved_vas.Maybe(texture_va); }
void ForgetResolvedTextureVa(u32 texture_va) { g_resolved_vas.Forget(texture_va); }
bool MaybeResolvedMemory(u32 base_page) { return ResolveLockReadbackOn() && g_resolved_memory.Maybe(base_page << 12); }  // port 2023
void ForgetResolvedMemory(u32 base_page) { g_resolved_memory.Forget(base_page << 12); }

// renut_memo_check: FindHostTextureLocked's kept slot against the map's 'slot' (null: none), whose answer it is.
[[gnu::noinline, gnu::cold]] static void CheckTextureMemoLocked(u32 texture_va, const std::unique_ptr<HostTexture> *slot) {
  const TextureMemo &memo = KeptTextureMemo(texture_va);
  if (memo.slot && memo.va == texture_va && MemoCheckDue(kMemoTextureSlot))
    MemoCompare(kMemoTextureSlot, memo.slot == slot, texture_va, MemoWord(memo.slot), MemoWord(slot));
}

[[gnu::cold]] void TexturesHoldingLocked(const DepthImage *image, std::vector<HostTexture *> &out) {  // port 1546
  for (const auto &[va, t] : g_textures)
    if (t && t->held.get() == image)
      out.push_back(t.get());
}

HostTexture *FindHostTextureLocked(u32 texture_va) {
  if (const TextureMemo &memo = TextureMemoFor(texture_va); memo.slot && memo.va == texture_va)
    return memo.slot->get();  // port 1437: a recent one, without the map (whose answer takes two divisions)
  auto it = g_textures.find(texture_va);
  if (MemoMark()) [[unlikely]]
    CheckTextureMemoLocked(texture_va, it != g_textures.end() ? &it->second : nullptr);
  return it != g_textures.end() ? it->second.get() : nullptr;
}

#if defined(NFSMW_MOTOR_BASE)
void MarkTextureUnlockedLocked(u32 resource_va) {
  // nfsmw-nx (2026-12-09, Deko3D-NFSMW's): with the texture's stacked copy (key va | 1, a 2D texture read through
  // tfetch3D); the texture epoch bumped so no kept slot answers for it before its check.
  bool any = false;
  for (const u32 key : {resource_va, resource_va | 1u}) {
    auto it = g_textures.find(key);
    if (it == g_textures.end() || !it->second)
      continue;
    HostTexture &t = *it->second;
    t.unlocked = true;
    t.unlock_frame = g_frame;
    t.lock_driven = true;
    t.checked_frame = UINT64_MAX;
    any = true;
  }
  if (any)
    ++g_texture_epoch;
}
#endif

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-10-19): the texture presented for a Swap's front buffer. NFSMW resolves
// the frame into one header and presents another of the same memory (its first run: the resolve to 4000C380, the Swap
// of 4000C340): as when sampling (BindTextureLocked), the resolve that wrote those texels wins (ResolvedAlias).
HostTexture *FindPresentTextureLocked(u32 texture_va) {
  if (const auto *header = texture_va ? GuestPtr<const d3d::BaseTexture>(texture_va) : nullptr) {
    const TextureFetch fetch = TextureFetch::FromHeader(header->Format);
    if (fetch.IsTexture()) {
      u32 desc[6];
      MaskedDesc(fetch, desc);
      if (HostTexture *resolved = ResolvedAlias(texture_va, fetch, desc))
        return resolved;
    }
  }
  return FindHostTextureLocked(texture_va);
}
#endif

// Port 1252 (nfsmw-nx, 2026-12-26; reworked: render/present_alias_rule.h).
REXCVAR_DEFINE_BOOL(renut_present_resolved_alias, true, "Renut",
                    "Swap given another texture header than the one the frame was resolved through, over the same memory, shows "
                    "what the resolve wrote (nfsmw-nx: no frame was shown). Nothing changes for a game that gives Swap the "
                    "texture it resolved into. false: only the header's own texture, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool PresentResolvedAliasOn() {
  static const bool on = REXCVAR_GET(renut_present_resolved_alias);
  return on;
}
static u32 PresentThroughLatestLocked(u32 texture_va, const d3d::TextureFetchConstant &format, const HostTexture *latest);
u32 PresentTextureVaLocked(u32 texture_va, const d3d::TextureFetchConstant &format) {
  // Port 1437: the page alone for the usual answer (the header's own texture was resolved last), the rest out of line.
  HostTexture *const *resolved = g_resolve_targets.find(TextureFetch::HeaderAddressWord(format.dword[1]) >> 12);
  if (!resolved || !*resolved || (*resolved)->guest_va == texture_va) [[likely]]
    return texture_va;
  return PresentResolvedAliasOn() ? PresentThroughLatestLocked(texture_va, format, *resolved) : texture_va;
}
[[gnu::noinline, gnu::cold]] static u32 PresentThroughLatestLocked(u32 texture_va, const d3d::TextureFetchConstant &format,
                                                                   const HostTexture *latest) {
  const TextureFetch fetch = TextureFetch::FromHeader(format);
  u32 desc[6];
  MaskedDesc(fetch, desc);
  const u32 shown = PresentTextureVa(true, texture_va,
                                     {latest->guest_va, latest->texture && latest->slot != UINT32_MAX,
                                      latest->words != nullptr, SameDataOrTwin(latest->desc, desc),
                                      FindHostTextureLocked(latest->guest_va) == latest});
  if (shown != texture_va) {
    static uint32_t logged = 0;
    if (logged++ < 4)
      RGPU_INFO("[renut] Swap of texture {:08X} shows {:08X}, the header the frame was resolved through ({}x{}; "
                "renut_present_resolved_alias)", texture_va, shown, latest->width, latest->height);
  }
  return shown;
}

// vivapinata-nx (2026-11-11, vivapinata_resolve_from_sibling): a slot that reads 't''s texels as stored: a view with the
// x, y, z, w mapping and no red-blue swap whatever the texture's own view does (2026-11-12: the RGBA8 resolve destinations
// are viewed with red and blue swapped, so the swizzle views could not serve). A copy through it into a texture of the
// same format writes the stored bytes back, as a resolve of the same target would have. A single-component format's
// mapping has its one channel in x. Kept with 't' among its swizzle views under a key no fetch swizzle has (those are
// 12 bits).
uint32_t RawViewSlotLocked(HostTexture &t) {
  constexpr u32 kRawKey = 0x80000688u;
  if (!t.texture)
    return kInvalidDescriptor;
  for (const HostTexture::SwizzleView &v : t.swizzle_views) {
    if (v.swizzle == kRawKey)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  desc.componentMapping = SwizzleMapping(0x688, false, t.host_format);
  HostTexture::SwizzleView v;
  v.swizzle = kRawKey;
  if (!MakeViewSlotLocked(t.texture.get(), desc, v.view, v.slot))
    return kInvalidDescriptor;
  t.swizzle_views.push_back(std::move(v));
  return t.swizzle_views.back().slot;
}

namespace {

// tekken6-nx (2026-11-25): fills a cube twin's six faces from the 2D texture's guest bytes, through the same staging
// upload every texture takes (Upload: buffer -> image). The first Switch build copied the 2D image to the faces on the
// GPU (an image-to-image copy of a BC1 texture into a cubemap's layers) and the GPU hung at Azazel's fight; the
// buffer -> image upload is the path every texture already uses on deko3d.
bool UploadCubeTwinFaces(HostTexture &c, const TextureFetch &fetch) {
  u32 block_width, block_height;
  FormatBlockSize(fetch.Format(), block_width, block_height);
  auto &s = State();
  plume::RenderCommandList *cmd = s.command_list;
  TransitionTextureLocked(&c, plume::RenderTextureLayout::COPY_DEST);
  const uint32_t bs = c.info.block_size;
  const bool vulkan = UsesVulkanBindings();
  for (uint32_t level = 0; level < c.mip_levels; ++level) {
    const uint32_t w = std::max(1u, c.width >> level);
    const uint32_t h = std::max(1u, c.height >> level);
    const uint32_t blocks_w = (w + bs - 1) / bs;
    const uint32_t blocks_h = (h + bs - 1) / bs;
    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    if (!layout.page)
      continue;
    LevelSource src;
    src.pitch_blocks = layout.pitch_texels / block_width;
    src.height_blocks = layout.height / block_height;
    src.x_blocks = layout.tail_x_blocks;
    src.y_blocks = layout.tail_y_blocks;
    src.z_offset = layout.tail_z;
    src.base = GuestPhysicalPtr<const uint8_t>((layout.page << 12) + layout.offset);
    const uint32_t row_bytes = blocks_w * c.info.host_block_bytes;
    const uint32_t row_align = c.info.decoded_blocks ? 256u * bs : 256u;
    const uint32_t row_pitch = (row_bytes + row_align - 1) / row_align * row_align;
    const uint32_t slice_pitch = row_pitch * blocks_h;
    UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(slice_pitch), 512);
    if (!staging)
      return false;
    ReadLevel(c.info, fetch, src, blocks_w, blocks_h, 1, static_cast<uint8_t *>(staging.cpu), row_pitch, slice_pitch);
    const uint32_t copy_w = std::min(blocks_w * bs, std::max(1u, c.alloc_width >> level));
    const uint32_t copy_h = std::min(blocks_h * bs, std::max(1u, c.alloc_height >> level));
    const plume::RenderBox level_box(0, 0, int32_t(copy_w), int32_t(copy_h), 0, 1);
    const uint32_t row_texels = row_pitch / c.info.host_block_bytes * bs;
    for (uint32_t face = 0; face < 6; ++face)
      cmd->copyTextureRegion(
          plume::RenderTextureCopyLocation::Subresource(c.texture.get(), level, face),
          plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, c.info.host, vulkan ? copy_w : blocks_w * bs,
                                                            vulkan ? copy_h : blocks_h * bs, 1, row_texels,
                                                            staging.ref.offset),
          0, 0, 0, !vulkan && c.info.decoded_blocks ? &level_box : nullptr);
  }
  TransitionTextureLocked(&c, plume::RenderTextureLayout::SHADER_READ);
  return true;
}

} // namespace

uint32_t CubeTwinSlotLocked(uint32_t index_word, const TextureFetch &fetch) {
  if (!CubeTwinOn())
    return kNullTextureCubeSlot;
  if (index_word & kStackedTextureBit)
    return kNullTextureCubeSlot;
  const uint32_t slot = index_word & ((1u << kResolutionScaleShift) - 1u);
  const auto owner = g_slot_owner.find(slot);
  if (owner == g_slot_owner.end())
    return kNullTextureCubeSlot;
  HostTexture &t = *owner->second.first;
  if (!t.texture || t.dimension != TextureDimension::Tex2D || t.stacked || t.render_target || t.gpu_written)
    return kNullTextureCubeSlot;
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return kNullTextureCubeSlot;
  if (!t.cube_twin) {
    static const uint32_t max_twins = uint32_t(std::max(1, REXCVAR_GET(renut_cube_twin_max)));
    if (g_cube_twins_alive >= max_twins)
      return kNullTextureCubeSlot;
    auto c = std::make_unique<HostTexture>();
    c->dimension = TextureDimension::Cube;
    c->guest_format = t.guest_format;
    c->info = t.info;
    c->width = t.width;
    c->height = t.height;
    c->depth = 6;
    c->mip_levels = t.mip_levels;
    c->host_format = t.host_format;
    c->alloc_width = t.alloc_width;
    c->alloc_height = t.alloc_height;
    c->texture = Video::Device()->createTexture(plume::RenderTextureDesc::Texture(
        plume::RenderTextureDimension::TEXTURE_2D, t.alloc_width, t.alloc_height, 1, t.mip_levels, 6, t.host_format,
        plume::RenderTextureFlag::CUBE));
    if (!c->texture)
      return kNullTextureCubeSlot;
    c->texture->setName("renut cube twin");
    plume::RenderTextureViewDesc view_desc = plume::RenderTextureViewDesc::TextureCube(t.host_format);
    view_desc.componentMapping =
        SwizzleMapping(owner->second.second, t.view_swap_red_blue, t.host_format, t.view_x_source);
    c->view = c->texture->createTextureView(view_desc);
    if (!c->view)
      return kNullTextureCubeSlot;
    c->layout = plume::RenderTextureLayout::UNKNOWN;
    c->slot = Video::AllocateTextureSlotLocked();
    if (c->slot == kInvalidDescriptor) {
      c->slot = UINT32_MAX;
      return kNullTextureCubeSlot;
    }
    Video::SetTextureSlotLocked(c->slot, c->texture.get(), c->view.get());
    t.cube_twin = std::move(c);
    ++g_cube_twins_alive;
    t.cube_twin_content = UINT64_MAX;
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_WARN("[cube] frame {}: a 2D texture ({}x{}, {} levels, host format {}) sampled as a cube: its cube twin "
                "made (slot {})", g_frame, t.width, t.height, t.mip_levels, int(t.host_format), t.cube_twin->slot);
  }
  // Filled again when the 2D content may have changed: small textures every frame (a few KB of guest bytes), others
  // when their content hash or upload state moves.
  const bool small = uint64_t(t.alloc_width) * t.alloc_height <= 256u * 256u;
  const uint64_t content = small ? g_frame : (t.content_hash ^ (uint64_t(t.uploaded) << 63));
  if (t.cube_twin_content != content) {
    if (!UploadCubeTwinFaces(*t.cube_twin, fetch))
      return kNullTextureCubeSlot;
    t.cube_twin_content = content;
  }
  return t.cube_twin->slot;
}

void ReleaseHostTextureLocked(u32 texture_va, bool levels) {
  DropAltResolveForVaLocked(texture_va);  // port 972
  if (levels && !g_level_textures.empty())  // port 1078
    DropLevelTexturesLocked([texture_va](const LevelTexture &e) { return e.va == texture_va; });
  // Port 614: a texture's own-address depth read (its slot | 2) goes with it.
  if (!(texture_va & 3))
    ReleaseHostTextureLocked(texture_va | 2, levels);
  auto it = g_textures.find(texture_va);
  if (it == g_textures.end())
    return;
  Retire(*it->second);
  ForgetTextureMemo(texture_va);
  g_textures.erase(it);
}


// Port 161 (from fnxf_xiii, its note of 2026-11-16; banjo_deko3d_vertex_texture_barrier): a texture made readable
// goes through a Fragments barrier (plume_deko3d): later draws' fragments wait, their VERTEX work does not, so a vertex
// shader that samples a texture written earlier in the frame (fnxf_xiii: FF XIII's flare samples the frame's linear
// depth, a resolve, 64 times around the light) could read it before the write had landed (the flare blinked at random).
// A draw whose vertex shader samples textures, after any GPU write since the last such barrier, gets a Primitives
// barrier (all earlier work finished) with the texture cache dropped. Pixel-shader reads keep the lighter barrier.
uint64_t g_gpu_writes_since_vertex_barrier = 0;  // (counted by NoteGpuWriteLayoutLocked, textures.h)

void VertexTextureBarrierLocked() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_deko3d_vertex_texture_barrier)); });
  if (!on || !IsDeko3D() || g_gpu_writes_since_vertex_barrier == 0)
    return;
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  // plume_deko3d: a SHADER_READ barrier without a texture drops the texture cache and waits (a null texture is
  // "written" and "sampled" there); the COMPUTE stage makes it Primitives.
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                plume::RenderTextureBarrier(nullptr, plume::RenderTextureLayout::SHADER_READ));
  g_gpu_writes_since_vertex_barrier = 0;
}

void TransitionTextureSlowLocked(HostTexture *texture, plume::RenderTextureLayout layout) {  // (textures.h)
  using L = plume::RenderTextureLayout;
  MoveLayoutLocked(texture->texture.get(), texture->layout, layout, LayoutSet(L::COPY_DEST, L::COPY_SOURCE, L::RESOLVE_DEST),
                   kCopyLayouts, false);
}

// Port 1434 (host code round, 2026-12-27): the one body of the three transitions (a texture's, a surface's, a hand-over image's),
// which were three with the same tests; see textures.h.
[[gnu::noinline, gnu::noclone]]
void MoveLayoutLocked(plume::RenderTexture *texture, plume::RenderTextureLayout &current, plume::RenderTextureLayout layout,
                      uint32_t copies_to, uint32_t copies_from, bool idle_before_depth_write) {
  ++g_layout_epoch;  // banjo-nx (2026-10-26)
  NoteGpuWriteLayoutLocked(layout);  // port 161 (banjo_deko3d_vertex_texture_barrier)
  const bool deko3d = IsDeko3D();
  const bool was_read = ReadOnlyLayout(current);
  // banjo-nx (2026-10-19, banjo_deko3d_barrier_lean): a layout only read in, both sides: deko3d has no image layouts,
  // and two reads need no ordering.
  if (was_read && ReadOnlyLayout(layout) && deko3d && banjo::renut_gpu::Deko3DBarrierLeanOn()) {
    current = layout;
    return;
  }
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  // sasrt-nx (2026-11-04, sasrt_deko3d_copy_wait): leaving a copy layout on deko3d is a copy-stage move too: plume
  // then emits DkBarrier_Full, the only barrier that waits for the copy engine (a fragment barrier drains the 3D
  // engine only, and the draw could sample a texture the engine was still writing).
  const bool copy = LayoutIn(copies_to, layout) ||
                    (LayoutIn(copies_from, current) && deko3d && banjo::renut_gpu::Deko3DCopyWaitOn());
  current = layout;
  const plume::RenderTextureBarrier barrier(texture, layout);
  cmd->barriers(copy ? plume::RenderBarrierStage::COPY : plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &barrier, 1);
  // Port 587 (TransitionSurfaceSlowLocked).
  if (idle_before_depth_write && was_read && layout == plume::RenderTextureLayout::DEPTH_WRITE && deko3d &&
      banjo::renut_gpu::DepthWriteAfterReadIdleOn())
    cmd->barriers(plume::RenderBarrierStage::COMPUTE, static_cast<const plume::RenderBufferBarrier *>(nullptr), 0u);
}

// Port 569 (textures.h).
TextureIntHost TextureIntHostOf(plume::RenderFormat format) {
  using F = plume::RenderFormat;
  switch (format) {
  case F::R8_UNORM:
  case F::R8G8_UNORM:
  case F::R8G8B8A8_UNORM:
  case F::B8G8R8A8_UNORM:
  case F::R4G4B4A4_UNORM:
  case F::R16_UNORM:
  case F::R16G16_UNORM:
  case F::R16G16B16A16_UNORM:
    return TextureIntHost::Unorm;
  case F::R8_SNORM:
  case F::R8G8_SNORM:
  case F::R8G8B8A8_SNORM:
  case F::R16_SNORM:
  case F::R16G16_SNORM:
  case F::R16G16B16A16_SNORM:
    return TextureIntHost::Snorm;
  default:
    return TextureIntHost::Other;
  }
}
uint32_t TextureDataSources(plume::RenderFormat format) {
  if (SingleComponent(format))
    return 0xFu;
  if (TwoComponent(format)) {
    static std::atomic<int8_t> repeated_slot{0};  // port 1178
    const bool repeated =
        ::rex::LatchedFlag(repeated_slot, [] { return bool(REXCVAR_GET(renut_two_component_swizzle)); });
    return repeated ? 0xFu : 0x3u;
  }
  return 0xFu;
}

namespace {
// Port 1438 (host code round, 2026-12-27): BindTextureLocked's parts that few binds take, each a function of its own: the
// header that differs from the device's fetch, a texture made or thrown away, another image's content, the content's check,
// the log lines and traces. What is left in BindTextureLocked is the way of a texture that is there and as described. The
// same tests in the same order, except that tests without effects may answer sooner.
[[gnu::noinline, gnu::cold]] void LogBoundByDevice(u32 texture_va, const u32 desc[6], const u32 device_desc[6]) {
  static uint32_t logged = 0;
  if (logged++ < 16)
    RGPU_INFO("[flash] frame {}: texture {:08X} bound by the device's fetch constant: its header describes other "
              "data (desc {:08X} {:08X} {:08X} vs the device's {:08X} {:08X} {:08X})",
              g_frame, texture_va, desc[1], desc[2], desc[5], device_desc[1], device_desc[2], device_desc[5]);
}
[[gnu::noinline, gnu::cold]] void LogStaleHeader(u32 texture_va, const u32 desc[6], const u32 device_desc[6]) {
  static uint32_t logged = 0;
  if (logged++ < 16)
    RGPU_INFO("[flash] frame {}: texture {:08X} sampled through the device's fetch constant{}: its header (same "
              "data) is stale: dword0 {:08X}/{:08X} dword3 {:08X}/{:08X} dword5 {:08X}/{:08X} (header/device)",
              g_frame, texture_va, banjo::renut_gpu::DeviceSwizzleOn() ? "" : " NOT (key off)", desc[0],
              device_desc[0], desc[3], device_desc[3], desc[5], device_desc[5]);
}
[[gnu::noinline, gnu::cold]] void LogResolveDropped(u32 texture_va, const HostTexture &t, const u32 desc[6]) {
  static uint32_t logged = 0;
  if (logged++ < 64)
    RGPU_WARN("[flash] frame {}: resolve destination {:08X} ({}x{} fmt {}) dropped for a fetch of other data "
              "(desc {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} -> {:08X} {:08X} {:08X} {:08X} {:08X} {:08X})",
              g_frame, texture_va, t.width, t.height, u32(t.guest_format), t.desc[0], t.desc[1], t.desc[2], t.desc[3],
              t.desc[4], t.desc[5], desc[0], desc[1], desc[2], desc[3], desc[4], desc[5]);
}
[[gnu::noinline, gnu::cold]] void LogMadeOverResolve(u32 texture_va, const TextureFetch &fetch, const HostTexture &r,
                                                     const u32 desc[6]) {
  static uint32_t logged = 0;
  if (logged++ < 64)
    RGPU_WARN("[flash] frame {}: texture {:08X} (format {}) made from guest memory over resolve destination "
              "{:08X} ({}x{} format {}; desc {:08X} {:08X} {:08X} vs {:08X} {:08X} {:08X})",
              g_frame, texture_va, u32(fetch.Format()), r.guest_va, r.width, r.height, u32(r.guest_format),
              r.desc[1], r.desc[2], r.desc[5], desc[1], desc[2], desc[5]);
}
// banjo_renut_diag_resolve_trace, once a texture and frame: 0 a resolve destination sampled, 1 a depth resolve's words by
// their view, 2 by a copy ('source': the resolve).
[[gnu::noinline, gnu::cold]] void TraceSampledLocked(HostTexture &t, u32 texture_va, int what, const HostTexture *source) {
  if (t.trace_frame == g_frame)
    return;
  t.trace_frame = g_frame;
  if (what == 0)  // banjo-nx (package 28): banjo_renut_diag_resolve_trace
    RGPU_INFO("[trace] sample resolved {:08X} ({}x{} levels {} fmt {})", texture_va, t.width, t.height,
              t.extra_levels ? 1 + t.extra_levels : 1, u32(t.host_format));
  else if (what == 1)  // banjo-nx (2026-10-19): which resolves' words are read, by the view
    RGPU_INFO("[trace] sample depth words (view) {:08X} ({}x{}) from the resolve of {:08X}", texture_va, t.width,
              t.height, source->guest_va);
  else  // banjo-nx (2026-10-18): which header samples a depth resolve's words
    RGPU_INFO("[trace] sample depth words {:08X} ({}x{}) from the resolve of {:08X}", texture_va, t.width, t.height,
              source->guest_va);
}

// The header's fetch and the device's (both textures) differ in a field a texture is made from: which of them is taken.
[[gnu::noinline]] void BindDifferingHeader(u32 texture_va, const TextureFetch &device_fetch, TextureFetch &fetch,
                                           u32 (&desc)[6]) {
  u32 device_desc[6];
  MaskedDesc(device_fetch, device_desc);
  if (!SameData(desc, device_desc)) {
    LogBoundByDevice(texture_va, desc, device_desc);
    fetch = device_fetch;
    std::memcpy(desc, device_desc, sizeof(desc));
    return;
  }
  // banjo-nx (2026-10-20, the colour flash, banjo_renut_device_swizzle): the same data, other described fields.
  // SetTexture copies dwords 0, 3 and 5 of the header into the device's fetch constant as they are (signs, pitch,
  // tiling; swizzle, number format, exponent adjust; dimension, packed mips, mip address) and changes only dword
  // 4's mip levels (the sampler's MinMipLevel / MaxMipLevel; d3d_native_state.cpp SetTexture): a header that
  // differs in 0, 3 or 5 is stale. Games build headers as stack temporaries (RenderDoc capture of Ryujinx, frame
  // 5437: a bloom level's header rewritten with the swizzle 1,1,0,0 turned the whole frame yellow); the device's
  // copy is what the GPU reads. The periodic report counts them ("[flash] header vs device", by dword).
  u32 differ = 0;
  for (int i = 0; i < 6; ++i)
    differ |= desc[i] != device_desc[i] ? 1u << i : 0u;
  if (!differ)
    return;
  banjo::renut_gpu::CountHeaderDescDiffer(differ);
  if (fetch.Swizzle() != device_fetch.Swizzle())
    banjo::renut_gpu::CountDeviceSwizzle(uint32_t(g_frame));
  if (differ & 0x29u) {
    LogStaleHeader(texture_va, desc, device_desc);
    if (banjo::renut_gpu::DeviceSwizzleOn()) {
      fetch = device_fetch;
      std::memcpy(desc, device_desc, sizeof(desc));
    }
  }
}

// 't' holds its content in another image: a depth hand-over's source (banjo-nx, 2026-10-19, banjo_deko3d_depth_handover), or
// ('cascades') its slices in the cascades' array (ssasr-nx, 2026-12-01, ssasr_cascade_layers). The binding goes there.
[[gnu::noinline]] void BindElsewhereLocked(HostTexture &t, u32 swizzle, uint32_t x_source, bool cascades, BindEffects *fx,
                                           TextureBinding &binding) {
  const plume::RenderComponentMapping mapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format, x_source);
  if (t.handed_from || t.held_current) {
    const uint32_t handed = DepthHandOverSlotLocked(t, mapping, fx);
    if (handed != UINT32_MAX) {
      binding.slot = handed;
      binding.hw_srgb = false;
      binding.host_format = plume::RenderFormat::UNKNOWN;  // port 569: another image's
    }
  }
  if (cascades && t.stacked) {
    const uint32_t layered = CascadeLayersSlotLocked(t, mapping, fx);
    if (layered != UINT32_MAX)
      binding.slot = layered;
  }
}

// Port 1078 (renut_resolve_level_textures): a level a resolve wrote, read alone: its own texture, as level 0.
[[gnu::noinline]] void BindLevelLocked(HostTexture &level, u32 swizzle, BindEffects *fx, TextureBinding &binding) {
  level.used_frame = g_frame;
  FlushResolveMipsLocked(level);
  TransitionTextureLocked(&level, plume::RenderTextureLayout::SHADER_READ);
  if (fx)
    fx->transition[0] = &level;
  binding.dimension = level.dimension;
  binding.slot = SlotForSwizzle(level, swizzle);
  binding.host_format = level.host_format;
  binding.exp_offset = level.mua2_exp_offset;
  if (level.handed_from || level.held_current)  // its content where it is
    BindElsewhereLocked(level, swizzle, 0, false, fx, binding);
  binding.scale = level.scale;
  binding.lod_scale = level.extra_levels ? level.scale : RenderScale{};
  binding.level_view = true;
}

// The memory was last resolved into through another header, which describes the same data (ResolvedAlias).
[[gnu::noinline]] void BindResolvedLocked(HostTexture &resolved, u32 swizzle, BindEffects *fx, TextureBinding &binding) {
  resolved.used_frame = g_frame;
  if (resolved.words) {
    banjo::renut_gpu::CountDepthFloatSampled();  // banjo-nx (2026-10-18): a depth resolve's float target sampled
    DepthResolveReadLocked(resolved, 1);         // vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread)
  }
  if (resolved.mips_pending)
    FlushResolveMipsLocked(resolved);  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips)
  TransitionTextureLocked(&resolved, plume::RenderTextureLayout::SHADER_READ);
  if (fx) {
    fx->transition[0] = &resolved;
    fx->float_sampled = resolved.words != nullptr;
  }
  binding.dimension = resolved.dimension;
  binding.slot = SlotForSwizzle(resolved, swizzle);
  binding.host_format = resolved.words ? plume::RenderFormat::UNKNOWN : resolved.host_format;  // port 569
  binding.exp_offset = resolved.mua2_exp_offset;  // port 939 (mua2-nx, mua2_fixed16_snorm)
  if (resolved.handed_from || resolved.held_current || resolved.stacked)
    BindElsewhereLocked(resolved, swizzle, resolved.view_x_source, true, fx, binding);
  binding.stacked = resolved.stacked;
  binding.scale = resolved.scale;
  binding.lod_scale = resolved.extra_levels ? resolved.scale : RenderScale{};
}

// A resolve destination sampled through a fetch constant that differs from its header only in fields that leave the data
// alone (the mip range, say) keeps what the resolve wrote. ('t''s description is not 'desc'.)
[[gnu::noinline]] bool OtherData(const HostTexture &t, const u32 (&desc)[6]) {
  return !(t.gpu_written && SameDataOrTwin(t.desc, desc)) && !SignsOnly(t.desc, desc);  // sasrt-nx: SignsOnly
}

// The slot's texture was made for other data: parked or retired.
[[gnu::noinline]] void DropForOtherDataLocked(std::unique_ptr<HostTexture> &slot, u32 slot_key, u32 texture_va,
                                              const u32 desc[6]) {
  // banjo-nx (2026-10-18, the one-frame colour flashes): a texture only the GPU has the content of, thrown away for a
  // fetch constant that reads the memory otherwise; the new one is filled from guest memory, which the resolve never
  // wrote (zero: green through the game's colour encoding on deko3d; stale on Vulkan).
  if (slot->gpu_written)
    LogResolveDropped(texture_va, *slot, desc);
  // port 168 (banjo_renut_texture_park): kept a while for its content's return
  if (Parkable(*slot)) {
    ParkLocked(slot_key, slot);
  } else {
    Retire(*slot);
    slot.reset();
  }
}

// The slot's texture over a depth resolve or (asura-nx) a stacked alias of a colour one, not a resolve's itself: dropped when
// its image is not what the source's copy needs.
[[gnu::noinline]] void DropForSourceLocked(std::unique_ptr<HostTexture> &slot, u32 texture_va, const HostTexture *depth_source,
                                           const HostTexture *stacked_source, RenderScale scale) {
  // renut-ultimate (port 64, 2026-11-10, sasrt_texture_scale_size_check; sasrt-nx's GPU hang): the same code at another
  // size. Codes 4 and 6 are the dynamic resolution's settable ones: their ratio changes at each step and RenderScale
  // compares the code only, so a texture over a depth resolve made at 666 lines kept that image at 702. WordsViewSlot
  // then refused it (the sizes differ) and CopyDepthWords copied the scale's new, larger size into it: a GPU write past
  // the image, which hung the console once the memory batch packed live data behind it. ResolveTarget already makes a
  // destination again when alloc_width != scale.Size(width); this is the same rule for the textures sampling it.
  if (banjo::renut_gpu::TextureScaleSizeCheckOn() && slot && !slot->gpu_written && slot->texture && depth_source &&
      scale.code != 0 && plume::RenderFormatBlockWidth(slot->host_format) <= 1 &&
      (slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    static uint64_t remade = 0;
    if (const uint64_t n = ++remade; n <= 8 || (n & (n - 1)) == 0)
      RGPU_INFO("[renut] texture {:08X} over a depth resolve made again: {}x{} host, its scale's size now {}x{} (the "
                "code's size changed; sasrt_texture_scale_size_check; {} so far)", texture_va, slot->alloc_width,
                slot->alloc_height, scale.Size(slot->width), scale.Size(slot->height), n);
    Retire(*slot);
    slot.reset();
  }
  if (stacked_source && slot && !slot->gpu_written &&  // asura-nx
      (slot->host_format != stacked_source->host_format ||
       slot->view_swap_red_blue != stacked_source->view_swap_red_blue ||
       slot->view_x_source != stacked_source->view_x_source || slot->mip_levels != 1 ||
       slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    Retire(*slot);
    slot.reset();
  }
}

// A texture for the slot, which has none. False: not supported (the entry stays, so that it is not tried again every draw).
[[gnu::noinline, gnu::cold]] bool MakeBoundTextureLocked(std::unique_ptr<HostTexture> &slot, u32 texture_va, const TextureFetch &fetch,
                                              const u32 (&desc)[6], const HostTexture *depth_source,
                                              const HostTexture *stacked_source, RenderScale scale) {
  // banjo-nx (2026-10-18, the colour flashes): memory a resolve wrote, sampled as other data than the resolve's
  // (ResolvedAlias said no) and not as its depth words: this texture is made from guest memory, which only has what
  // the CPU wrote there.
  if (!depth_source && !stacked_source) {
    HostTexture *const *latest = g_resolve_targets.find(fetch.BasePage());
    if (latest && *latest && (*latest)->texture) {
      const HostTexture &r = **latest;
      LogMadeOverResolve(texture_va, fetch, r, desc);
      // Port 937 (mua2-nx, 2026-12-08, mua2_renut_lut_readback): a 2D colour resolve read as a 3D texture (MUA2's colour-grading
      // LUT) gets its resolves written back to guest memory, where this texture's uploads read them.
      if (fetch.Dimension() == TextureDimension::Tex3D && r.dimension == TextureDimension::Tex2D && !r.words)
        NoteLutAliasPage(fetch.BasePage());
      else
        ReadBackReinterpretedResolveLocked(**latest);  // port 1320
    }
  }
  slot = std::make_unique<HostTexture>();
  slot->guest_va = texture_va;
  std::memcpy(slot->desc, desc, sizeof(desc));
  slot->view_x_source = stacked_source ? stacked_source->view_x_source : 0;  // port 1172
  if (Create(*slot, fetch, false, stacked_source ? stacked_source->host_format : plume::RenderFormat::UNKNOWN,
             stacked_source ? stacked_source->view_swap_red_blue : false, scale))
    return true;
  static uint32_t logged = 0;
  if (logged++ < 16) {
    RGPU_WARN("Texture {:08X}: format {} {}x{}x{} not supported", texture_va,
              u32(fetch.Format()), slot->width, slot->height, slot->depth);
  }
  Retire(*slot);
  return false;
}

// A depth resolve's words sampled through 't', a texture over its memory. True: through their own view (the binding is
// done); false: copied into 't'.
[[gnu::noinline]] bool BindDepthWordsLocked(HostTexture &t, HostTexture &source, u32 texture_va, u32 slot_key, u32 swizzle,
                                            BindEffects *fx, TextureBinding &binding) {
  // banjo-nx (banjo_gpu_depth_words_view, package 28): the resolve's words themselves, not a copy. Port 614: a copy for
  // the read through the resolve's own address (slot_key | 2; FNV-NX 456df7cd: its console's GPU stalled right after
  // the first such read through the words' view).
  const uint32_t words_slot = (slot_key & 2) ? UINT32_MAX : WordsViewSlot(t, source, swizzle);
  const bool viewed = words_slot != UINT32_MAX;
  if (viewed) {
    t.copied_resolve = 0;  // its own texture has not got them: copied in full if the view is not used later
    TransitionTextureLocked(source.words.get(), plume::RenderTextureLayout::SHADER_READ);
    if (fx) {
      fx->transition[0] = source.words.get();
      fx->words_viewed = true;
    }
    binding.dimension = t.dimension;
    binding.slot = words_slot;
    binding.stacked = false;
    binding.scale = t.scale;
    binding.lod_scale = RenderScale{};
  }
  banjo::renut_gpu::CountDepthWords(viewed);
  if (banjo::renut_gpu::ResolveTraceOn()) [[unlikely]]
    TraceSampledLocked(t, texture_va, viewed ? 1 : 2, &source);
  if (!viewed)
    CopyDepthWords(t, source);
  return viewed;
}

// dishonored-nx (2026-10-31, dishonored_renut_zero_level_recheck; port 104): a level was all zeros at the upload:
// the whole data hashed, at most 24 textures a frame, uploaded again once it changed.
[[gnu::noinline, gnu::cold]] void RecheckZeroLevelsLocked(HostTexture &t, const TextureFetch &fetch) {
  static uint64_t budget_frame = 0;
  static uint32_t budget = 0;
  if (budget_frame != g_frame) {
    budget_frame = g_frame;
    budget = 24;
  }
  if (budget) {
    --budget;
    ++g_zero_rechecks;
    t.zero_check_frame = g_frame;
    if (ContentHash(fetch, t) != t.zero_hash) {
      ++g_zero_reuploads;
      t.uploaded = Upload(t, fetch, false);
    }
  }
  static uint64_t report_frame = 0;
  if (g_frame - report_frame >= 600) {
    report_frame = g_frame;
    RGPU_INFO("[levels] textures with an all-zero level: {} marked, {} whole-data checks, {} uploaded again after "
              "their data came in (dishonored_renut_zero_level_recheck)",
              g_zero_marked, g_zero_rechecks, g_zero_reuploads);
  }
}

// The content check of the frame of the slot's texture, at a bind. False: a parked texture took the slot (bound again).
[[gnu::noinline]] bool CheckBoundLocked(std::unique_ptr<HostTexture> &slot, u32 slot_key, u32 texture_va,
                                        const TextureFetch &fetch, const u32 desc[6]) {
  HostTexture &t = *slot;
  t.checked_frame = g_frame;
  if (!fetch.Tiled()) {
    RefreshLinearLocked(t, fetch);
  } else {
    const uint64_t hash = CheckedHash(fetch, t, true);  // banjo-nx (2026-10-19, render-thread proposal 1)
    if (!t.uploaded || hash != t.content_hash) {
      // port 168 (banjo_renut_texture_park): a parked texture of this address with this content goes back in place of
      // an upload (the slot then holds it; bound again from the top, where its check of this frame is already done)
      // (port 1094: not when the samples agree with what is there and other bytes changed: the parked are told apart by
      // their samples alone)
      if (hash && !(t.uploaded && t.content_hash == hash + 1) && TakeParkedLocked(slot_key, slot, desc, hash))
        return false;
      t.content_hash = hash;
      t.uploaded = Upload(t, fetch, false);
    } else if (t.zero_levels && g_frame - t.zero_check_frame >= 8) {
      RecheckZeroLevelsLocked(t, fetch);
    }
  }
  // banjo-nx (2026-10-19, the colour flash): a texture neither a resolve nor an upload filled is sampled with what
  // its new image's memory held (deko3d does not clear it).
  if (!t.uploaded) {
    static uint32_t logged = 0;
    if (logged++ < 32)
      RGPU_WARN("[flash] frame {}: texture {:08X} ({}x{} format {}{}) sampled with nothing written to it (the "
                "upload from guest memory failed)",
                g_frame, texture_va, t.width, t.height, u32(fetch.Format()), fetch.Tiled() ? ", tiled" : "");
  }
  return true;
}

// sasrt-nx (2026-10-20, sasrt_renut_texture_fetch_only): a fetch constant set without SetTexture: its own texture,
// keyed by its base address. renut-ultimate: bit 1 marks the key (a header's address has neither low bit; kameo-nx's
// stacked views below use bit 0), bit 0 a stacked fetch (FillTextures' SampleAsStacked marks the device's copy).
// 0: no texture.
[[gnu::noinline, gnu::cold]] u32 FetchOnlyKey(const TextureFetch &device_fetch) {
  if (!device_fetch.IsTexture() || !banjo::renut_gpu::TextureFetchOnlyOn())
    return 0;
  // renut-ultimate (audit, 2026-11-07): bits 2-11 a hash of the data the fetch describes, so one page sampled as two
  // textures keeps both (with one key, each change between them made the texture again).
  u32 key_desc[6];
  MaskedDesc(device_fetch, key_desc);
  u32 key_hash = 0;
  for (const u32 word : key_desc)
    key_hash = (key_hash ^ word) * 0x9E3779B1u;
  return 2u | (device_fetch.Stacked() ? 1u : 0u) | (key_hash >> 22) << 2 | u32(device_fetch.BasePage()) << 12;
}

// Colour channels all gamma, alpha not: the one kind of texture an sRGB view may stand for (WantHardwareSrgb,
// DmcWantHardwareSrgbRgba8). Asked first, before their keys: few textures are.
[[gnu::always_inline]] inline bool GammaColourSigns(const TextureFetch &fetch) {
  return (fetch.dword[0] & 0x0FCu) == 0x0FCu && (fetch.dword[0] & 0x300u) != 0x300u;
}
static_assert(u32(TextureSign::Gamma) == 3);

// Port 614 (f3_depth_resolve_own_address_read): the depth resolve destination at this address read as 8_8_8_8 through
// its words: a slot of its own (| 2), the destination kept. Texture headers are 4-byte aligned: bits 0 and 1 are free.
[[gnu::noinline]] bool OwnAddressRead(const HostTexture &own, u32 texture_va, const TextureFetch &fetch, const u32 (&desc)[6]) {
  static std::atomic<int8_t> own_address_read_slot{0};  // port 1178
  if (!::rex::LatchedFlag(own_address_read_slot, [] { return bool(REXCVAR_GET(f3_depth_resolve_own_address_read)); }) ||
      !OtherData(own, desc) || DepthWordsSource(fetch) != &own)
    return false;
  static uint32_t logged = 0;
  if (logged++ < 8)
    RGPU_INFO("[depth read] texture {:08X}: its depth resolve ({}x{}) read as 8_8_8_8 through its own address: the "
              "depth words, the resolve destination kept (f3_depth_resolve_own_address_read)", texture_va,
              own.width, own.height);
  return true;
}
}  // namespace

TextureBinding BindTextureLocked(u32 texture_va, const TextureFetch &device_fetch, BindEffects *fx) {
  TextureBinding binding;
  binding.dimension = HostDimension(device_fetch);
  binding.slot = NullSlot(binding.dimension);
  if (!texture_va) [[unlikely]] {
    texture_va = FetchOnlyKey(device_fetch);
    if (!texture_va)
      return binding;
  }
  const auto *header = (texture_va & 2u) ? nullptr : GuestPtr<const d3d::BaseTexture>(texture_va);
  if (!header && !(texture_va & 2u))
    return binding;
  TextureFetch fetch = header ? TextureFetch::FromHeader(header->Format) : device_fetch;
  // kameo-nx (2026-11-03, banjo_renut_fetch3d_on_2d): FillTextures marks a 2D fetch stacked for a shader that reads it through
  // tfetch3D: a host texture of its own (a header can be sampled both ways), reached by the 3D table's stacked path.
  const bool as_stacked = device_fetch.Stacked() && !fetch.Stacked() && fetch.IsTexture();
  if (as_stacked)
    fetch.dword[1] |= 1u << 10;
  // SetTexture copied the header into the device's fetch constant. A header
  // that no longer matches it was a temporary the game has overwritten since
  // (a command buffer runs after its recording thread's stack moved on); the
  // device's copy is what the GPU reads.
  if (!fetch.IsTexture() || fetch.BasePage() != device_fetch.BasePage())
    fetch = device_fetch;
  if (!fetch.IsTexture())
    return binding;

  u32 desc[6];
  MaskedDesc(fetch, desc);
  // banjo-nx (2026-10-18, the one-frame colour flashes): a header read while the game rewrites it (Ryujinx run 34: a
  // bloom level's header with dwords 3-5 still zero, read as a 1D texture of other data) dropped the resolve's texture
  // and made one from guest memory. The device's copy, taken at SetTexture, is what the GPU reads: it wins whenever the
  // two describe different data.
  if (device_fetch.IsTexture() && DescDiffers(fetch, device_fetch))
    BindDifferingHeader(texture_va, device_fetch, fetch, desc);
  const u32 swizzle = fetch.Swizzle();
  // banjo-nx (2026-10-20, SASRT's finding): Renut does not apply the fetch constant's exponent adjust (the result times
  // 2^adjust). Counted, so a log shows whether the game uses it (the "[renut] exponent adjust" line).
  if (const int adjust = fetch.ExpAdjust())
    banjo::renut_gpu::CountExpAdjust(adjust);
  if (!g_level_textures.empty()) [[unlikely]] {
    if (HostTexture *level = LevelTextureFor(texture_va, device_fetch, desc)) {
      BindLevelLocked(*level, swizzle, fx, binding);
      return binding;
    }
  }
  if (HostTexture *resolved = ResolvedAlias(texture_va, fetch, desc);
      resolved && !FollowMovedResolveLocked(texture_va, fetch, desc)) {  // (port 2024: the header's own resolve, moved here)
    BindResolvedLocked(*resolved, swizzle, fx, binding);
    return binding;
  }
  u32 slot_key = as_stacked ? texture_va | 1 : texture_va;  // kameo-nx (2026-11-03)
  std::unique_ptr<HostTexture> *held = &TextureSlot(slot_key);
  if (HostTexture *own = held->get(); own && std::memcmp(own->desc, desc, sizeof(desc)) != 0) [[unlikely]] {
    if (own->gpu_written && own->words && !(slot_key & 3) && OwnAddressRead(*own, texture_va, fetch, desc)) {
      slot_key = texture_va | 2;
      held = &TextureSlot(slot_key);
      own = held->get();
    }
    if (own && std::memcmp(own->desc, desc, sizeof(desc)) != 0 && OtherData(*own, desc) &&
        !(slot_key == texture_va && FollowMovedResolveLocked(texture_va, fetch, desc)))  // port 2024
      DropForOtherDataLocked(*held, slot_key, texture_va, desc);
  }
  std::unique_ptr<HostTexture> &slot = *held;
  // What a depth resolve wrote to the memory (only the GPU has it), which is
  // at the resolve's scale; guest data is at the guest size.
  HostTexture *depth_source = nullptr, *stacked_source = nullptr;
  if (!(slot && slot->gpu_written)) {
    RenderScale scale;
    if (HostTexture *source = DepthWordsSource(fetch)) [[unlikely]] {
      EnsureDepthWordsLocked(*source);  // banjo-nx (banjo_renut_depth_words_lazy)
      if (fx)
        fx->depth_source = true;  // banjo-nx (2026-10-19, render-thread proposal 3)
      depth_source = source;
      scale = source->scale;
    } else if (fetch.Stacked() && AsuraStackedResolveAliasOn()) {
      // asura-nx (asura_renut_stacked_resolve_alias): a stacked 2D array over a colour resolve destination's tiled 2D
      // slices (UE3's colour-grading LUT: a 16x512 resolve sampled as 16x16x16) is copied from the resolve, layer by
      // layer. None with the key off: everything below as before.
      stacked_source = StackedResolveSource(fetch);
      if (stacked_source) {
        stacked_source->has_stacked_alias = true;
        scale = stacked_source->scale;
      }
    }
    if (slot && slot->scale != scale) [[unlikely]] {
      Retire(*slot);
      slot.reset();
    }
    if (depth_source || stacked_source) [[unlikely]]
      DropForSourceLocked(slot, texture_va, depth_source, stacked_source, scale);
    if (!slot && !MakeBoundTextureLocked(slot, texture_va, fetch, desc, depth_source, stacked_source, scale)) [[unlikely]]
      return binding;  // keep the entry so it is not retried every draw
  }
  HostTexture &t = *slot;
  if (banjo::renut_gpu::ResolveTraceOn() && t.gpu_written) [[unlikely]]
    TraceSampledLocked(t, texture_va, 0, nullptr);
  // One that could not be made is not marked used: it goes once idle, and the
  // next bind tries again (the bindless table may have room by then).
  if (!t.texture)
    return binding;
  t.used_frame = g_frame;

  if (!t.gpu_written) {
    if (depth_source) [[unlikely]] {
      if (BindDepthWordsLocked(t, *depth_source, texture_va, slot_key, swizzle, fx, binding))
        return binding;
    } else if (stacked_source) [[unlikely]] {
      CopyStackedResolve(t, *stacked_source);  // asura-nx
    } else if (t.checked_frame != g_frame && !CheckBoundLocked(slot, slot_key, texture_va, fetch, desc)) {
      return BindTextureLocked(texture_va, device_fetch, fx);
    }
  }
  if (t.words) {
    DepthResolveReadLocked(t);  // vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread): before its transition
    banjo::renut_gpu::CountDepthFloatSampled();  // banjo-nx (2026-10-18): a depth resolve's float target sampled
  }
  if (t.mips_pending)
    FlushResolveMipsLocked(t);  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips)
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
  if (fx) {
    fx->transition[0] = &t;
    fx->float_sampled = t.words != nullptr;
    fx->slot_texture = !depth_source && !stacked_source;  // banjo-nx (2026-10-27): RefreshBindingLocked's
  }
  binding.dimension = t.dimension;
  const bool want_srgb = GammaColourSigns(fetch) && !(t.handed_from || t.held_current) &&
                         (WantHardwareSrgb(fetch, t.host_format) ||  // asura-nx
                          DmcWantHardwareSrgbRgba8(fetch, t, depth_source != nullptr, stacked_source != nullptr));
  binding.slot = SlotForSwizzle(t, swizzle, want_srgb);
  binding.hw_srgb = want_srgb && binding.slot != t.slot;
  binding.host_format = t.words ? plume::RenderFormat::UNKNOWN : t.host_format;  // port 569
  binding.exp_offset = t.mua2_exp_offset;  // port 939 (mua2-nx, mua2_fixed16_snorm)
  if (t.handed_from || t.held_current || t.stacked) [[unlikely]]
    BindElsewhereLocked(t, swizzle, t.view_x_source, true, fx, binding);
  binding.stacked = t.stacked;
  binding.scale = t.scale;
  binding.lod_scale = t.extra_levels ? t.scale : RenderScale{};
  return binding;
}

uint32_t g_texture_page_epochs[kTextureEpochBuckets] = {};  // banjo-nx (2026-10-27): textures.h
uint32_t g_texture_va_epochs[kTextureEpochBuckets] = {};
TextureEpochFilter g_texture_epoch_filter;  // port 1613: textures.h
void BumpTextureBindings(u32 page, u32 va) {
  BumpTexturePage(page);
  BumpTextureVa(va);
}

u32 g_refresh_kind = 0;  // pgr4-nx (2026-12-08): textures.h

// pgr4-nx (2026-12-08, the 16.5 ms goal; renut_texture_check_ahead, A/B 513): a texture's content check (once a frame,
// at its first use) read the texture's record and its guest extent's store cards and serial groups cold: 2.79 us a
// slot against 0.59 for a memo answer, ~148k a 10 s in the console's Tokyo race (run e35_steady), ~4 % of the render
// thread. A frame checks its textures in nearly the last frame's order, a few draws apart: each check is kept in this
// frame's list (the record and its extent), and the check asks for the lines of the one that came after it in the
// last frame's list (found by its place there, kept in the record: an order that shifts finds its place again at the
// next check). Dense lists, read in order: no line is read to find what to ask for. Prefetches only.
// Off by default: console e38 +0.6 % a draw (75 cycles, half a standard error), no gain shown, though 99.6 % of the
// checks asked for ahead came next.
REXCVAR_DEFINE_BOOL(renut_texture_check_ahead, false, "Renut",
                    "Renut's renderer: the textures' content checks kept in their order a frame, and each check "
                    "prefetches the record and store cards of the texture checked after it in the last frame. "
                    "Prefetches only. In-run A/B 513 (off by default: no gain on the console)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
struct CheckAhead {
  HostTexture *t;
  u32 pages[2], counts[2];
};
std::vector<CheckAhead> g_checks_now, g_checks_last;
uint64_t g_checks_frame = 0;
uint64_t g_check_ahead_asked = 0, g_check_ahead_met = 0;  // the 10 s line's: asked for, and the asked one checked next
uint64_t g_checks_last_count = 0;  // the 10 s line's (read on another thread: not the vector's size)
HostTexture *g_check_ahead_expect = nullptr;
bool CheckAheadOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_texture_check_ahead)); });
  return on && banjo::renut_gpu::g_ab_off_plain != 513;
}
// After texture 't' was checked (its extent known): kept in this frame's list; the next one's lines asked for.
// Port 1430: out of line (off by default; its list's growth was half of RefreshBindingLocked).
[[gnu::noinline, gnu::cold]] void CheckAheadStep(HostTexture &t) {
  if (g_checks_frame != g_frame) {
    std::swap(g_checks_now, g_checks_last);
    g_checks_now.clear();
    g_checks_frame = g_frame;
    g_checks_last_count = g_checks_last.size();
  }
  g_check_ahead_met += g_check_ahead_expect == &t;
  const bool placed = t.check_order_frame + 1 == g_frame && t.check_order < g_checks_last.size() &&
                      g_checks_last[t.check_order].t == &t;
  const u32 next = placed ? t.check_order + 1 : UINT32_MAX;
  t.check_order = u32(g_checks_now.size());
  t.check_order_frame = g_frame;
  const u32 pages0 = t.sample_sizes[0] ? (t.sample_sizes[0] + 4095u) >> 12 : 0u;
  const u32 pages1 = t.sample_sizes[1] ? (t.sample_sizes[1] + 4095u) >> 12 : 0u;
  g_checks_now.push_back({&t, {t.sample_pages[0], t.sample_pages[1]}, {pages0, pages1}});
  g_check_ahead_expect = nullptr;
  if (next < g_checks_last.size()) {
    const CheckAhead &n = g_checks_last[next];
    // (Addresses only: the record may be gone since; a prefetch of any address reads nothing.)
    __builtin_prefetch(&n.t->gpu_written);
    __builtin_prefetch(&n.t->hash_interval);
    __builtin_prefetch(&n.t->checked_frame);
    __builtin_prefetch(&n.t->sample_known);
    for (u32 i = 0; i < 2; ++i)
      if (n.pages[i] && n.counts[i])
        PrefetchCardRange(n.pages[i], n.counts[i]);
    g_check_ahead_expect = n.t;
    ++g_check_ahead_asked;
  }
}
}  // namespace
std::string CheckAheadReport() {
  const std::string out = fmt::format("texture checks asked for ahead (renut_texture_check_ahead, A/B 513): {}, {} of them "
                                      "checked next; {} checks last frame",
                                      g_check_ahead_asked, g_check_ahead_met, g_checks_last_count);
  g_check_ahead_asked = g_check_ahead_met = 0;
  return out;
}

namespace {
// Port 1432 (host code round, 2026-12-27): what RefreshBindingLocked does for a texture whose bytes its few tests did not
// prove: a linear one, a volume, the first check, one after a lock, no cards.
[[gnu::noinline]] void RefreshBytesLocked(HostTexture &t, const FetchPairs &words) {
  TextureFetch fetch;
  words.Store(fetch.dword);
  if (!fetch.Tiled()) {
    g_refresh_kind = 1;
    RefreshLinearLocked(t, fetch);
    return;
  }
  g_refresh_kind = 3;  // (CheckedHash makes it 2 when the cards prove the bytes)
  const uint64_t hash = CheckedHash(fetch, t, true);
  if (!t.uploaded || hash != t.content_hash) {
    t.content_hash = hash;
    t.uploaded = Upload(t, fetch, false);
    g_refresh_kind = 4;
  }
}
// Its cards are read and clean ('proven'), or show a page written: the hash the upload is decided by.
[[gnu::noinline]] void RefreshUploadLocked(HostTexture &t, const FetchPairs &words, bool proven) {
  TextureFetch fetch;
  words.Store(fetch.dword);
  const uint64_t hash = proven ? t.last_hash : HashAgain(fetch, t, true, true);
  if (!t.uploaded || hash != t.content_hash) {
    t.content_hash = hash;
    t.uploaded = Upload(t, fetch, false);
    g_refresh_kind = 4;
  }
}

// The check itself, once a texture and frame (the tests that answer without it are RefreshBindingLocked's).
[[gnu::noinline]] bool RefreshContentLocked(HostTexture &t, u32 texture_va, const TextureFetch &device_fetch) {
  // The fetch BindTextureLocked takes: the header's, or the device's where the header no longer describes the same
  // data or (banjo_renut_device_swizzle) differs in dwords 0, 3 or 5 (its logs and counters left out).
  // renut-ultimate (audit, 2026-11-07): a slot bound by its fetch constant alone (sasrt_renut_texture_fetch_only, address
  // 0) checks its content from the device's fetch, as its bind does.
  // Port 1430 (host code round, 2026-12-27): one test of the words' difference (render/content_check_rule.h) where two
  // masked copies and two loops stood.
  const auto *header = texture_va ? GuestPtr<const d3d::BaseTexture>(texture_va) : nullptr;
  if (!header && (texture_va || !banjo::renut_gpu::TextureFetchOnlyOn())) [[unlikely]]
    return false;
  const FetchPairs device = FetchPairs::Of(device_fetch.dword);
  FetchPairs fetch = header ? PairsFromHeader(&header->Format, TextureFetch::HeaderAddressWord) : device;
  const CheckFetch pick = PickCheckFetch(fetch, device);
  if (pick != CheckFetch::kHeader) [[unlikely]] {
    if (pick == CheckFetch::kNone)
      return false;
    if (pick == CheckFetch::kDevice || banjo::renut_gpu::DeviceSwizzleOn())
      fetch = device;
  }
  t.checked_frame = g_frame;
  // Port 1432: CheckedHash's usual way in line for a tiled texture that is no volume, its extent known, nothing locked
  // since, the cards on: its cards are read, and clean they prove the bytes. The fetch itself is not needed for it, so it
  // stays in registers. The same tests and effects in the same order; with any other answer the functions above.
  const bool tiled = (fetch.w01 & 0x80000000u) != 0;
  const bool volume = (fetch.w45 >> 41 & 3u) == u32(TextureDimension::Tex3D);
  if (!tiled || volume || !t.sample_known || !banjo::renut_gpu::StoreCardsOn() ||
      uint32_t(g_lock_serial.load(std::memory_order_acquire)) != t.lock_seen || banjo::renut_gpu::StoreCardsVerifyOn())
      [[unlikely]] {
    RefreshBytesLocked(t, fetch);
  } else if (ExtentClean(t, t.hash_interval)) [[likely]] {
    t.hash_interval = u32(CardsInterval());
    g_refresh_kind = 2;  // pgr4-nx (renut_steady_census): proven by the cards
    banjo::renut_gpu::CountTextureCards(SampledExtentBytes(t), 0);
    if (!t.uploaded || t.last_hash != t.content_hash) [[unlikely]]
      RefreshUploadLocked(t, fetch, true);
  } else {
    g_refresh_kind = 3;
    RefreshUploadLocked(t, fetch, false);
  }
  if (CheckAheadOn()) [[unlikely]]
    CheckAheadStep(t);  // pgr4-nx (A/B 513)
  frame_objects::Used(&t.gpu_written, 1);  // port 1563: the check's line, and the header it read
  if (header)
    frame_objects::Used(&header->Format, 1);
  return true;
}
}  // namespace

bool RefreshBindingLocked(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRefreshBinding);  // blur-nx (2026-11-17)
  HostTexture *t = fx.transition[0];
  if (!t || fx.depth_source || fx.words_viewed || fx.handover_surface || fx.handover_image || fx.transition[1])
    return false;
  t->used_frame = g_frame;
  // A resolve's alias, or a texture the GPU wrote: BindTextureLocked checks nothing for them.
  if (!fx.slot_texture || t->gpu_written || t->checked_frame == g_frame) {
    g_refresh_kind = 0;
    return true;
  }
  return RefreshContentLocked(*t, texture_va, device_fetch);
}
// Port 1613 (textures.h): the same tests in the same order as RefreshBindingLocked and RefreshContentLocked.
[[gnu::noinline]] RefreshKind RefreshKindOf(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx) {
  if (!fx.transition[0] || fx.depth_source || fx.words_viewed || fx.handover_surface || fx.handover_image || fx.transition[1])
    return RefreshKind::kWhole;
  if (!fx.slot_texture)
    return RefreshKind::kAlias;
  const auto *header = texture_va ? GuestPtr<const d3d::BaseTexture>(texture_va) : nullptr;
  if (!header)
    return RefreshKind::kWhole;
  const FetchPairs device = FetchPairs::Of(device_fetch.dword);
  const FetchPairs fetch = PairsFromHeader(&header->Format, TextureFetch::HeaderAddressWord);
  if (PickCheckFetch(fetch, device) != CheckFetch::kHeader)
    return RefreshKind::kWhole;
  const bool tiled = (fetch.w01 & 0x80000000u) != 0;
  const bool volume = (fetch.w45 >> 41 & 3u) == u32(TextureDimension::Tex3D);
  return tiled && !volume ? RefreshKind::kCards : RefreshKind::kWhole;
}
uint32_t TextureLockSerial() { return uint32_t(g_lock_serial.load(std::memory_order_acquire)); }
bool TextureRefreshPlain() {
  return banjo::renut_gpu::StoreCardsOn() && !banjo::renut_gpu::StoreCardsVerifyOn() && !CheckAheadOn() && !frame_objects::g_ahead;
}

namespace {
// Memo over the fetch constant: while memexport results are pending, every
// draw asks for its textures' extents (DrawNeedsExportFlush), and the layout
// math cost more than the rest of the check.
struct ExtentEntry {
  uint32_t key[6];
  uint32_t pages[2];
  uint32_t sizes[2];
  bool valid;
};
// banjo-nx (2026-10-23, render-thread round): 2,048 entries (96 KB): the city binds 400-odd textures a frame, which
// the 256 of before missed often enough to do the layout math again for most of them.
ExtentEntry g_extent_memo[2048];

ExtentEntry &ExtentSlot(const uint32_t key[6]) {
  uint32_t hash = 0;
  for (int i = 0; i < 6; ++i)
    hash = (hash ^ key[i]) * 0x9E3779B1u;
  return g_extent_memo[hash >> 21];
}
}  // namespace

void PrefetchTextureGuestExtent(const TextureFetch &fetch) {
  __builtin_prefetch(&ExtentSlot(fetch.dword));
}

void TextureGuestExtent(const TextureFetch &fetch, uint32_t pages[2], uint32_t sizes[2]) {
  using Entry = ExtentEntry;
  static_assert(sizeof(fetch.dword) == sizeof(Entry::key));
  // banjo-nx (2026-10-19, render-thread proposal 4): a plain static table of 256 (12 KB): both callers run on the render
  // thread (the draw's export check, KnowGuestExtent), and the thread-local one (48 KB, more than the A57's L1) cost a
  // call to read the thread pointer at every access (-mtp=soft).
  uint32_t key[6];
  std::memcpy(key, fetch.dword, sizeof(key));
  Entry &entry = ExtentSlot(key);
  if (entry.valid && std::memcmp(entry.key, key, sizeof(key)) == 0) {
    std::memcpy(pages, entry.pages, sizeof(entry.pages));
    std::memcpy(sizes, entry.sizes, sizeof(entry.sizes));
    return;
  }

  uint32_t base_bytes, mip_bytes;
  GetTextureDataSizes(fetch, base_bytes, mip_bytes);
  pages[0] = fetch.BasePage();
  sizes[0] = base_bytes;
  pages[1] = mip_bytes ? fetch.MipPage() : 0;
  sizes[1] = mip_bytes;
  std::memcpy(entry.key, key, sizeof(key));
  std::memcpy(entry.pages, pages, sizeof(entry.pages));
  std::memcpy(entry.sizes, sizes, sizeof(entry.sizes));
  entry.valid = true;
}

HostTexture *GetResolveTextureLocked(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                                     const d3d::TextureFetchConstant *header_format, uint32_t cover_pixels) {
  return ResolveTarget(texture_va, format, scale, header_format, cover_pixels, false, nullptr);  // port 76 (212)
}

// Port 1078 (renut_resolve_level_textures; rules in render/level_texture_rule.h): see textures.h and LevelTexture above.
HostTexture *GetResolveLevelTextureLocked(u32 texture_va, u32 level, plume::RenderFormat format, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format, bool plain) {
  if (!texture_va || (texture_va & 3u) || !level || !LevelTexturesOnLocked())
    return nullptr;
  if (!header_format) {
    const auto *header = GuestPtr<const d3d::BaseTexture>(texture_va);
    if (!header)
      return nullptr;
    header_format = &header->Format;
  }
  const TextureFetch fetch = TextureFetch::FromHeader(*header_format);
  if (!fetch.IsTexture() || fetch.Dimension() != TextureDimension::Tex2D || fetch.Stacked() || fetch.Border())
    return nullptr;
  u32 width = 0, height = 0, depth = 0;
  fetch.Size(width, height, depth);
  if (!TextureHasLevel(width, height, level))
    return nullptr;
  static const bool dest_levels = REXCVAR_GET(nier_resolve_dest_levels);
  if (dest_levels && !banjo::renut_gpu::HostMipsOn()) {  // port 628's destinations with the guest's levels
    const auto it = g_textures.find(texture_va);
    const HostTexture *dest = it != g_textures.end() ? it->second.get() : nullptr;
    if (LevelTakenByDestination(true, plain, fetch.MaxMipLevel(), level, dest && dest->texture, dest && dest->render_target,
                                dest && dest->host_format == format, dest && dest->scale == scale,
                                dest && !dest->extra_levels ? dest->mip_levels : 0u)) {
      DropLevelTexturesLocked([=](const LevelTexture &e) { return e.va == texture_va && e.level == level; });  // older
      return nullptr;
    }
  }
  u32 desc[6];
  MaskedDesc(fetch, desc);
  // The header describes other data now: its levels are not this texture's.
  DropLevelTexturesLocked(
      [&](const LevelTexture &e) { return e.va == texture_va && !SameLevelTextureData(e.desc, desc); });
  const u32 level_w = LevelTexels(width, level), level_h = LevelTexels(height, level);
  LevelTexture *entry = nullptr;
  for (size_t i = 0; i < g_level_textures.size(); ++i) {
    LevelTexture &e = g_level_textures[i];
    if (e.va != texture_va || e.level != level)
      continue;
    const HostTexture *t = e.t.get();
    if (t && t->texture && t->host_format == format && t->scale == scale && t->width == level_w && t->height == level_h &&
        t->alloc_width == scale.Size(level_w) && t->alloc_height == scale.Size(level_h))
      entry = &e;
    else
      DropLevelTextureAtLocked(i);
    break;
  }
  if (!entry) {
    // Within the bounds: the longest unused go first.
    const uint64_t about = uint64_t(scale.Size(level_w)) * scale.Size(level_h) * plume::RenderFormatSize(format);
    while (LevelTexturesFull(g_level_textures.size() + 1, g_level_texture_bytes + about)) {
      size_t oldest = 0;
      for (size_t i = 1; i < g_level_textures.size(); ++i)
        if (g_level_textures[i].t->used_frame < g_level_textures[oldest].t->used_frame)
          oldest = i;
      if (g_level_textures.empty() || !LevelTextureOld(g_level_textures[oldest].t->used_frame, g_frame)) {
        static uint32_t refused = 0;
        if (refused++ < 4)
          RGPU_WARN("[renut] level {} of {:08X} ({}x{}) gets no texture of its own: {} of them, {} MB, all in use "
                    "(renut_resolve_level_textures)", level, texture_va, level_w, level_h, g_level_textures.size(),
                    g_level_texture_bytes >> 20);
        return nullptr;
      }
      DropLevelTextureAtLocked(oldest);
    }
    // The level described as a texture of its own: its size, one level.
    TextureFetch own = fetch;
    own.dword[2] = (own.dword[2] & ~0x3FFFFFFu) | (level_w - 1) | (level_h - 1) << 13;
    own.dword[4] &= ~0x3FCu;
    LevelTexture made;
    made.va = texture_va;
    made.level = level;
    std::memcpy(made.desc, desc, sizeof(desc));
    made.t = std::make_unique<HostTexture>();
    made.t->guest_va = texture_va;
    MaskedDesc(own, made.t->desc);
    if (!Create(*made.t, own, true, format, (own.Swizzle() & 7) != 0, scale, true)) {
      Retire(*made.t);
      return nullptr;
    }
    made.bytes = HostTextureBytes(*made.t);
    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    if (layout.page && layout.pitch_texels && layout.height) {
      made.first = (layout.page << 12) + layout.offset;
      made.end = made.first + u32(uint64_t(layout.pitch_texels) * layout.height * FormatBitsPerPixel(fetch.Format()) / 8);
    }
    // As a new resolve destination (ResolveTarget): discarded before something writes part of it.
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      TransitionTextureLocked(made.t.get(), plume::RenderTextureLayout::COLOR_WRITE);
      cmd->discardTexture(made.t->texture.get());
    }
    g_level_texture_bytes += made.bytes;
    g_level_textures.push_back(std::move(made));
    entry = &g_level_textures.back();
    if (const uint64_t n = ++g_level_textures_made; n <= 16 || (n & (n - 1)) == 0)
      RGPU_INFO("[renut] level {} of {:08X} ({}x{}): resolves go into its own {}x{} texture, format {} ({} made, {} binds so "
                "far; renut_resolve_level_textures)", level, texture_va, width, height, level_w, level_h, int(format), n,
                g_level_texture_binds);
  }
  entry->lock_seen = g_lock_serial.load(std::memory_order_acquire);
  HostTexture *t = entry->t.get();
  t->gpu_written = true;
  t->uploaded = true;
  t->used_frame = g_frame;
  return t;
}

HostTexture *GetDepthResolveTextureLocked(u32 texture_va, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format) {
  // Port 1624: a kept one is its page's for the words too: another depth destination of the page took the page's entry in
  // ResolveTarget first, and no kept one was left.
  if (header_format && banjo::renut_gpu::g_ab_off_plain != 1124 && !ResolveTargetExtrasOn()) [[likely]] {
    if (HostTexture *const kept = KeptResolveDestLocked(texture_va, ResolveDestKind(kDepthResolveFormat, scale, true), header_format);
        kept && kept->words) [[likely]] {
      NoteResolveDestLocked(*kept);
      ++g_depth_epoch;
      ++kept->resolves;
      return kept;
    }
  }
  TextureFetch fetch;
  HostTexture *t =
      ResolveTarget(texture_va, kDepthResolveFormat, scale, header_format, 0, true, &fetch);
  if (!t)
    return nullptr;
  if (!t->words) {
    auto words = std::make_unique<HostTexture>();
    words->width = t->width;
    words->height = t->height;
    words->scale = t->scale;
    words->alloc_width = t->alloc_width;
    words->alloc_height = t->alloc_height;
    words->host_format = kDepthResolveWordsFormat;
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(
        t->alloc_width, t->alloc_height, 1, kDepthResolveWordsFormat);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
    plume::RenderDevice *device = Video::Device();
    words->texture = device->createTexture(desc);
    if (!TextureCreated(words->texture.get())) {
      ReportDeviceLost(device);
      return nullptr;
    }
    words->texture->setName("renut depth resolve words");
    const plume::RenderTexture *targets[] = {t->texture.get(), words->texture.get()};
    t->depth_framebuffer = device->createFramebuffer(plume::RenderFramebufferDesc(targets, 2));
    if (!t->depth_framebuffer) {
      Video::RetireLocked(std::move(words->texture));
      return nullptr;
    }
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      TransitionTextureLocked(words.get(), plume::RenderTextureLayout::COLOR_WRITE);
      cmd->discardTexture(words->texture.get());
    }
    t->words = std::move(words);
  }
  HostTexture *&words_entry = g_depth_words[fetch.BasePage()];
  if (words_entry != t) {
    words_entry = t;
    ++g_texture_epoch;  // banjo-nx (2026-10-19, render-thread proposal 3): DepthWordsSource's answer changes
    BumpTexturePage(fetch.BasePage());  // banjo-nx (2026-10-27)
  }
  ++g_depth_epoch;  // banjo-nx (2026-10-19): the words of this destination may change with this resolve
  ++t->resolves;
  return t;
}

// ssasr-nx (2026-11-25): a 2D depth resolve target (the float image and its words, with their framebuffer) the size of
// 'like' (a stacked depth destination), for a resolve into one of its slices other than 0: the resolve is drawn here and
// its float image copied into the slice (render/draw.cpp). Sonic & SEGA All-Stars Racing resolves its three shadow
// cascades into slices 0-2 of one stacked 1024x1024 texture every frame; slices 1 and 2 were never written. Kept per
// size and scale.
HostTexture *GetDepthSliceScratchLocked(const HostTexture &like) {
  static std::unordered_map<uint64_t, std::unique_ptr<HostTexture>> scratch;
  const uint64_t key = (uint64_t(like.alloc_width) << 40) ^ (uint64_t(like.alloc_height) << 16) ^
                       uint64_t(like.host_format);
  auto &slot = scratch[key];
  if (slot && slot->texture && slot->words && slot->depth_framebuffer)
    return slot.get();
  plume::RenderDevice *device = Video::Device();
  auto t = std::make_unique<HostTexture>();
  t->width = like.width;
  t->height = like.height;
  t->scale = like.scale;
  t->alloc_width = like.alloc_width;
  t->alloc_height = like.alloc_height;
  t->host_format = like.host_format;
  t->render_target = true;
  plume::RenderTextureDesc desc =
      plume::RenderTextureDesc::Texture2D(like.alloc_width, like.alloc_height, 1, like.host_format);
  desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  t->texture = device->createTexture(desc);
  if (!TextureCreated(t->texture.get()))
    return nullptr;
  t->texture->setName("ssasr depth slice scratch");
  auto words = std::make_unique<HostTexture>();
  words->width = t->width;
  words->height = t->height;
  words->scale = t->scale;
  words->alloc_width = t->alloc_width;
  words->alloc_height = t->alloc_height;
  words->host_format = kDepthResolveWordsFormat;
  plume::RenderTextureDesc wdesc =
      plume::RenderTextureDesc::Texture2D(t->alloc_width, t->alloc_height, 1, kDepthResolveWordsFormat);
  wdesc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  words->texture = device->createTexture(wdesc);
  if (!TextureCreated(words->texture.get())) {
    Video::RetireLocked(std::move(t->texture));
    return nullptr;
  }
  words->texture->setName("ssasr depth slice scratch words");
  const plume::RenderTexture *targets[] = {t->texture.get(), words->texture.get()};
  t->depth_framebuffer = device->createFramebuffer(plume::RenderFramebufferDesc(targets, 2));
  if (!t->depth_framebuffer) {
    Video::RetireLocked(std::move(words->texture));
    Video::RetireLocked(std::move(t->texture));
    return nullptr;
  }
  t->words = std::move(words);
  slot = std::move(t);
  RGPU_INFO("[renut] depth resolve slice scratch made: {}x{} (format {}; ssasr-nx, the stacked shadow cascades)",
            slot->alloc_width, slot->alloc_height, u32(slot->host_format));
  return slot.get();
}

namespace {

// Single-level color targets the host levels are drawn into (plume's barriers
// cover a whole texture, so a level cannot be drawn while level 0 of the same
// texture is sampled) and multisampled resolves staged in: a bare target
// (texture, layout, size) and its framebuffer, by format and size. Kept for
// reuse.
struct ScratchTarget {
  HostTexture target;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  // Its bindless slot, for the next level down to read (ScratchSlot).
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = UINT32_MAX;
};

uint32_t ScratchSlot(ScratchTarget &scratch) {
  if (scratch.slot != UINT32_MAX)
    return scratch.slot;
  scratch.view = scratch.target.texture->createTextureView(
      plume::RenderTextureViewDesc::Texture2D(scratch.target.host_format));
  if (!scratch.view)
    return kInvalidDescriptor;
  scratch.slot = Video::AllocateTextureSlotLocked();
  if (scratch.slot != kInvalidDescriptor)
    Video::SetTextureSlotLocked(scratch.slot, scratch.target.texture.get(), scratch.view.get());
  return scratch.slot;
}
std::unordered_map<uint64_t, std::unique_ptr<ScratchTarget>> g_scratch_targets;
// The level pipelines, by render target format.
std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> g_mip_pipelines;

ScratchTarget *GetScratchTarget(plume::RenderFormat format, uint32_t width, uint32_t height) {
  const uint64_t key = uint64_t(format) << 40 | uint64_t(width) << 20 | height;
  auto &entry = g_scratch_targets[key];
  if (entry)
    return entry.get();
  auto scratch = std::make_unique<ScratchTarget>();
  HostTexture &t = scratch->target;
  plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(width, height, 1, format);
  desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
  plume::RenderDevice *device = Video::Device();
  t.texture = device->createTexture(desc);
  if (!TextureCreated(t.texture.get())) {
    t.texture.reset();
    ReportDeviceLost(device);
    return nullptr;
  }
  t.texture->setName("renut scratch target");
  t.host_format = format;
  t.width = t.alloc_width = width;
  t.height = t.alloc_height = height;
  const plume::RenderTexture *targets[] = {t.texture.get()};
  scratch->framebuffer = device->createFramebuffer(plume::RenderFramebufferDesc(targets, 1));
  if (!scratch->framebuffer) {
    Video::RetireLocked(std::move(t.texture));
    return nullptr;
  }
  // Like a resolve destination, defined before anything writes part of it.
  if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
    TransitionTextureLocked(&t, plume::RenderTextureLayout::COLOR_WRITE);
    cmd->discardTexture(t.texture.get());
  }
  entry = std::move(scratch);
  return entry.get();
}

plume::RenderPipeline *MipPipeline(plume::RenderFormat format) {
  auto &pipeline = g_mip_pipelines[uint32_t(format)];
  if (pipeline)
    return pipeline.get();
  auto &s = State();
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = s.texture_mip_ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = format;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  pipeline = s.device->createGraphicsPipeline(desc);
  if (!pipeline) {
    RGPU_ERROR("Texture mip pipeline creation failed (format {})", uint32_t(format));
    return nullptr;
  }
  pipeline->setName("renut texture mip");
  return pipeline.get();
}

// Level 0 of 't' without the fetch swizzle, in the texture table.
uint32_t Level0Slot(HostTexture &t) {
  if (t.level0_slot != UINT32_MAX)
    return t.level0_slot;
  plume::RenderTextureViewDesc desc = t.view_desc;
  desc.mipSlice = 0;
  desc.mipLevels = 1;
  desc.componentMapping = plume::RenderComponentMapping();
  t.level0_view = t.texture->createTextureView(desc);
  if (!t.level0_view)
    return kInvalidDescriptor;
  t.level0_slot = Video::AllocateTextureSlotLocked();
  if (t.level0_slot != kInvalidDescriptor)
    Video::SetTextureSlotLocked(t.level0_slot, t.texture.get(), t.level0_view.get());
  return t.level0_slot;
}

// Port 1309 (PES18-NX, JohnJames29, 2026-12-27: pes18_gpu_mips_direct there, -1.46 ms of GPU a frame at 1080 lines docked by its in-run
// A/B, PES 2018's replays): a scaled resolve destination's host levels were each drawn into a scratch target and copied into the
// texture, with the barriers of both. Now each is drawn into its own level: the same draws (shader, sampler, source texels, region),
// so the same texels, without the copies. deko3d only: a Direct3D 12 or Vulkan texture has one state for all its levels here, and
// its level above is read while the next is written.
REXCVAR_DEFINE_BOOL(renut_resolve_mips_direct, true, "Renut",
                    "deko3d renderer: a scaled resolve destination's host mip levels (banjo_renut_host_mips) are drawn straight into their "
                    "own level of the texture, not into a scratch target and copied. The same texels. In-run A/B 1015. false: scratch "
                    "targets and copies, as before. Read at start (PES18-NX)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MipsDirectOn() {
  static const bool on = REXCVAR_GET(renut_resolve_mips_direct) && IsDeko3D();
  return on && banjo::renut_gpu::g_ab_off_plain != 1015;
}

// The views, slots and framebuffers of the levels 1 to 'count', made at the first use; false: one is missing, none of the levels
// is to be drawn this way (a level left out would keep an older frame's texels).
bool LevelTargetsReady(HostTexture &t, uint32_t count) {
  static_assert(kMaxExtraLevels < std::extent_v<decltype(HostTexture::level_views)>);
  if (count >= std::size(t.level_views) || count >= t.mip_levels || t.dimension != TextureDimension::Tex2D || t.stacked)
    return false;
  for (uint32_t level = 1; level <= count; ++level) {
    if (!t.level_views[level]) {
      plume::RenderTextureViewDesc desc = t.view_desc;
      desc.format = t.host_format;  // as the scratch targets had, and the pipeline has
      desc.mipSlice = level;
      desc.mipLevels = 1;
      desc.componentMapping = plume::RenderComponentMapping();
      t.level_views[level] = t.texture->createTextureView(desc);
      if (!t.level_views[level])
        return false;
    }
    if (!t.level_framebuffers[level]) {
      const plume::RenderTexture *texture = t.texture.get();
      const plume::RenderTextureView *view = t.level_views[level].get();
      plume::RenderFramebufferDesc desc(&texture, 1);
      desc.colorAttachmentViews = &view;
      t.level_framebuffers[level] = State().device->createFramebuffer(desc);
      if (!t.level_framebuffers[level])
        return false;
    }
    if (level < count) {  // (the last one is no other's source)
      if (t.level_slots[level] == UINT32_MAX) {
        const uint32_t slot = Video::AllocateTextureSlotLocked();
        if (slot == kInvalidDescriptor)
          return false;
        Video::SetTextureSlotLocked(slot, t.texture.get(), t.level_views[level].get());
        t.level_slots[level] = slot;
      }
    }
  }
  return true;
}

} // namespace

HostTexture *ResolveStagingLocked(const HostTexture *dest) {
  ScratchTarget *scratch = GetScratchTarget(dest->host_format, dest->alloc_width, dest->alloc_height);
  return scratch ? &scratch->target : nullptr;
}

// blur-nx (2026-11-10, port 76; its key 219: blur_renut_resolve_exp_bias): see textures.h.
HostTexture *ResolveSourceStagingLocked(plume::RenderFormat format, uint32_t width, uint32_t height) {
  ScratchTarget *scratch = GetScratchTarget(format, width, height);
  return scratch ? &scratch->target : nullptr;
}

uint32_t ResolveSourceStagingSlotLocked(plume::RenderFormat format, uint32_t width, uint32_t height) {
  ScratchTarget *scratch = GetScratchTarget(format, width, height);
  return scratch ? ScratchSlot(*scratch) : kInvalidDescriptor;
}

// Port 720 (FNV-NX v1.1, its 6b932cf, textures.cpp): the levels' scratch targets go to COPY_SOURCE together, after the
// last level's draw, before the copies. Each was moved right before its own copy: a barrier between every two copies
// (on deko3d a wait for the GPU's work each time, the pending barriers combined only up to the first copy). The same
// copies, the same order. false: a transition before each copy, as before.
REXCVAR_DEFINE_BOOL(renut_resolve_mips_one_barrier, true, "Renut",
                    "A scaled resolve destination's host levels: the scratch targets made copy sources together before "
                    "the copies (one barrier). false: one before each copy, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

void UpdateResolveMipsLocked(HostTexture *texture, const plume::RenderRect &rect) {
  auto &s = State();
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!texture || !texture->texture || !texture->extra_levels || !cmd || !s.texture_mip_ps)
    return;
  HostTexture &t = *texture;
  plume::RenderPipeline *pipeline = MipPipeline(t.host_format);
  const uint32_t source_slot = Level0Slot(t);
  if (!pipeline || source_slot == kInvalidDescriptor)
    return;
  static const uint32_t kProfileLabel = gpu_profile::Label("resolve host mip levels");
  gpu_profile::Mark(s, kProfileLabel);

  // Each level is the 2x2 box of the one above: level 1 of level 0, the rest
  // of the previous level's scratch target. The rect is first widened to
  // whole texels of the smallest level, so each level's region is exactly
  // what the next one reads (the scratch targets are shared, and hold other
  // textures' texels outside what was drawn now).
  struct Level {
    ScratchTarget *scratch;
    plume::RenderRect region;
  };
  Level levels[kMaxExtraLevels] = {};
  const uint32_t count = std::min(t.extra_levels, uint32_t(std::size(levels)));
  const int32_t align = 1 << count;
  const plume::RenderRect aligned(rect.left & ~(align - 1), rect.top & ~(align - 1),
                                  (rect.right + align - 1) & ~(align - 1),
                                  (rect.bottom + align - 1) & ~(align - 1));
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
  uint32_t source = source_slot;
  if (MipsDirectOn() && LevelTargetsReady(t, count)) {  // port 1309
    for (uint32_t level = 1; level <= count; ++level) {
      const int32_t span = 1 << level;
      const int32_t width = int32_t(std::max(1u, t.alloc_width >> level)), height = int32_t(std::max(1u, t.alloc_height >> level));
      const plume::RenderRect region(std::min(aligned.left >> level, width), std::min(aligned.top >> level, height),
                                     std::min((aligned.right + span - 1) >> level, width),
                                     std::min((aligned.bottom + span - 1) >> level, height));
      if (region.right <= region.left || region.bottom <= region.top)
        break;
      // The level above, drawn just now, is read: a barrier each way between two levels.
      TransitionTextureLocked(&t, plume::RenderTextureLayout::COLOR_WRITE);
      cmd->setFramebuffer(t.level_framebuffers[level].get());
      cmd->setGraphicsPipelineLayout(s.utility_layout.get());
      cmd->setPipeline(pipeline);
      cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
      cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(region);
      UtilityPush push{};
      push.scale[0] = push.scale[1] = 1.0f;
      push.texture_index = source;
      push.sampler_index = kPointClampSamplerSlot;
      push.param0 = 2.0f;
      cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
      cmd->drawInstanced(3, 1, 0, 0);
      TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
      source = t.level_slots[level];
    }
    return;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t level = i + 1;
    const int32_t span = 1 << level;
    const uint32_t width = std::max(1u, t.alloc_width >> level);
    const uint32_t height = std::max(1u, t.alloc_height >> level);
    Level &l = levels[i];
    l.region = plume::RenderRect(std::min(aligned.left >> level, int32_t(width)),
                                 std::min(aligned.top >> level, int32_t(height)),
                                 std::min((aligned.right + span - 1) >> level, int32_t(width)),
                                 std::min((aligned.bottom + span - 1) >> level, int32_t(height)));
    if (l.region.right <= l.region.left || l.region.bottom <= l.region.top)
      break;
    l.scratch = GetScratchTarget(t.host_format, width, height);
    if (!l.scratch || source == kInvalidDescriptor) {
      l.scratch = nullptr;
      break;
    }
    if (i > 0) {
      // The level above, drawn just now, is read.
      TransitionTextureLocked(&levels[i - 1].scratch->target, plume::RenderTextureLayout::SHADER_READ);
    }
    TransitionTextureLocked(&l.scratch->target, plume::RenderTextureLayout::COLOR_WRITE);
    cmd->setFramebuffer(l.scratch->framebuffer.get());
    cmd->setGraphicsPipelineLayout(s.utility_layout.get());
    cmd->setPipeline(pipeline);
    cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
    // Pixel coordinates are texels of the level.
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(l.region);
    UtilityPush push{};
    push.scale[0] = push.scale[1] = 1.0f;
    push.texture_index = source;
    push.sampler_index = kPointClampSamplerSlot;
    push.param0 = 2.0f;
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
    source = ScratchSlot(*l.scratch);
  }

  TransitionTextureLocked(&t, plume::RenderTextureLayout::COPY_DEST);
  // port 720
  static std::atomic<int8_t> one_barrier_slot{0};  // port 1178
  const bool one_barrier =
      ::rex::LatchedFlag(one_barrier_slot, [] { return bool(REXCVAR_GET(renut_resolve_mips_one_barrier)); });
  if (one_barrier) {
    for (uint32_t i = 0; i < count; ++i) {
      if (levels[i].scratch)
        TransitionTextureLocked(&levels[i].scratch->target, plume::RenderTextureLayout::COPY_SOURCE);
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    const Level &l = levels[i];
    if (!l.scratch)
      continue;
    if (!one_barrier)
      TransitionTextureLocked(&l.scratch->target, plume::RenderTextureLayout::COPY_SOURCE);
    const plume::RenderBox box(l.region.left, l.region.top, l.region.right, l.region.bottom);
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::Subresource(t.texture.get(), i + 1, 0),
        plume::RenderTextureCopyLocation::Subresource(l.scratch->target.texture.get()),
        uint32_t(l.region.left), uint32_t(l.region.top), 0, &box);
  }
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
}

namespace {

// The host texture's levels in bytes, from its host format.
uint64_t HostTextureBytes(const HostTexture &t) {
  if (!t.texture)
    return 0;
  const uint32_t block = std::max(plume::RenderFormatBlockWidth(t.host_format), 1u);
  const uint64_t block_bytes = plume::RenderFormatSize(t.host_format);
  const uint32_t layers = t.stacked ? StackedLayers(t) : t.depth;
  uint64_t bytes = 0;
  for (uint32_t level = 0; level < t.mip_levels; ++level) {
    const uint64_t w = std::max(1u, t.alloc_width >> level);
    const uint64_t h = std::max(1u, t.alloc_height >> level);
    const uint64_t d = t.dimension == TextureDimension::Tex3D && !t.stacked
                           ? std::max(1u, t.depth >> level)
                           : layers;
    bytes += (w + block - 1) / block * ((h + block - 1) / block) * block_bytes * d;
  }
  if (t.words)
    bytes += HostTextureBytes(*t.words);
  return bytes;
}

} // namespace

TextureMemory TextureMemoryLocked() {
  TextureMemory usage;
  for (const auto &[va, t] : g_textures) {
    if (!t || !t->texture)
      continue;
    const uint64_t bytes = HostTextureBytes(*t);
    ++usage.textures;
    usage.bytes += bytes;
    if (t->render_target) {
      ++usage.resolve_targets;
      usage.resolve_bytes += bytes;
    }
  }
  for (const LevelTexture &e : g_level_textures) {  // port 1078
    ++usage.textures;
    ++usage.resolve_targets;
    usage.bytes += e.bytes;
    usage.resolve_bytes += e.bytes;
  }
  return usage;
}

namespace {
uint32_t SamplerSlotUncached(const TextureFetch &fetch, RenderScale lod_scale);
// The memo's miss: its entry is written.
[[gnu::noinline]] uint32_t FindSamplerSlot(const TextureFetch &fetch, RenderScale lod_scale, uint64_t key, uint64_t ratio,
                                           uint64_t &entry_key, uint64_t &entry_ratio, uint32_t &entry_slot) {
  const uint64_t mark = MemoMark();
  const bool kept = mark && entry_key == key && entry_ratio == (ratio ^ mark);  // (renut_memo_check)
  if (kept && !MemoCheckDue(kMemoSampler)) [[unlikely]]
    return entry_slot;
  const uint32_t slot = SamplerSlotUncached(fetch, lod_scale);
  if (kept) [[unlikely]]
    MemoCompare(kMemoSampler, entry_slot == slot, key, entry_slot, slot);
  entry_key = key;
  entry_ratio = ratio ^ mark;
  entry_slot = slot;
  return slot;
}
} // namespace

uint32_t SamplerSlotLocked(const TextureFetch &fetch, RenderScale lod_scale) {
  // Every draw asks for each of its textures: remember the answer by what the sampler is made from (port 1438, 2026-12-27:
  // sampler_key_rule.h, one word; the four fetch words, the scale, the least anisotropy and the 32-bit float flag were
  // compared one after the other, three of them asked for by calls).
  struct alignas(32) Memo {
    uint64_t key = 0;  // (no SamplerKey is 0)
    uint64_t ratio = 0;  // port 482: lod_scale's ratio when sd_renut_scale_ratio_keys is on, else 0
    uint32_t slot = 0;
  };
  static Memo memo[256];
  // sasrt-nx (2026-11-11, port 75; its formats batch, row 38: renut_float32_point_filter): the format's kind too (with the key
  // off two entries with one answer).
  const uint64_t key = SamplerKey(fetch.dword[0], fetch.dword[3], fetch.dword[4], fetch.dword[5], lod_scale.code,
                                  IsFloat32TextureFormat(fetch.Format()), MinAnisotropy());
  // (code 0 is 1x: its ratio never changes)
  const uint64_t ratio = lod_scale.code != 0 && ScaleRatioKeysOn() ? lod_scale.Ratio() : 0;  // port 482
  Memo &entry = memo[(key ^ key >> 31) * 0x9E3779B97F4A7C15ull >> 56];
  if (entry.key == key && entry.ratio == ratio) [[likely]]
    return entry.slot;
  return FindSamplerSlot(fetch, lod_scale, key, ratio, entry.key, entry.ratio, entry.slot);
}

namespace {

// The sampler slot for the fetch constant's sampler state, created the first
// time it is asked for.
[[gnu::cold]] uint32_t SamplerSlotUncached(const TextureFetch &fetch, RenderScale lod_scale) {
  auto address = [](TextureAddress mode) {
    switch (mode) {
    case TextureAddress::Wrap:
      return plume::RenderTextureAddressMode::WRAP;
    case TextureAddress::Mirror:
      return plume::RenderTextureAddressMode::MIRROR;
    case TextureAddress::Border:
    case TextureAddress::MirrorOnceBorder:
      return plume::RenderTextureAddressMode::BORDER;
    case TextureAddress::MirrorOnce:
    case TextureAddress::MirrorOnceBorderHalf:
      return plume::RenderTextureAddressMode::MIRROR_ONCE;
    default:
      return plume::RenderTextureAddressMode::CLAMP;
    }
  };
  auto filter = [](TextureFilter f) {
    return f == TextureFilter::Point ? plume::RenderFilter::NEAREST : plume::RenderFilter::LINEAR;
  };

  plume::RenderSamplerDesc desc;
  desc.addressU = address(fetch.Address(0));
  desc.addressV = address(fetch.Address(1));
  desc.addressW = address(fetch.Address(2));
  desc.magFilter = filter(fetch.MagFilter());
  desc.minFilter = filter(fetch.MinFilter());
  desc.mipmapMode = fetch.MipFilter() == TextureFilter::Point ? plume::RenderMipmapMode::NEAREST
                                                              : plume::RenderMipmapMode::LINEAR;
  // MaxAnisotropy stores 2..5 for ratios 2:1..16:1 (its table at 0x82003CA8).
  const uint32_t aniso = fetch.Anisotropy();
  desc.anisotropyEnabled = aniso > 1 && aniso <= 5;
  desc.maxAnisotropy = desc.anisotropyEnabled ? (1u << (aniso - 1)) : 1;
  // renut_anisotropic_filtering: the least a mipmapped, linearly filtered
  // texture gets (render targets' host levels keep their own filtering).
  const uint32_t min_anisotropy = MinAnisotropy();
  if (min_anisotropy > desc.maxAnisotropy && lod_scale.code == 0 &&
      desc.minFilter == plume::RenderFilter::LINEAR &&
      desc.magFilter == plume::RenderFilter::LINEAR &&
      fetch.MipFilter() != TextureFilter::BaseMap && fetch.MaxMipLevel() > fetch.MinMipLevel()) {
    desc.anisotropyEnabled = true;
    desc.maxAnisotropy = min_anisotropy;
  }
  // banjo-nx (2026-10-28, GPU block, banjo_renut_anisotropy_cap: not pixel-identical, off by default): at most the cap.
  // The samplers made, by the game's ratio, logged now and then.
  {
    static uint64_t made[6] = {};  // by the fetch constant's field: 0-1 none, 2-5 2:1-16:1
    ++made[std::min<uint32_t>(aniso, 5u)];
    const uint64_t total = made[0] + made[1] + made[2] + made[3] + made[4] + made[5];
    if ((total & (total - 1)) == 0 && total >= 16)
      RGPU_INFO("[renut] samplers made: {} without anisotropy, {} at 2:1, {} at 4:1, {} at 8:1, {} at 16:1 (the game's "
                "own; banjo_renut_anisotropy_cap {})",
                made[0] + made[1], made[2], made[3], made[4], made[5], AnisotropyCap());
    const uint32_t cap = AnisotropyCap();
    if (cap && desc.anisotropyEnabled && desc.maxAnisotropy > cap) {
      desc.maxAnisotropy = cap;
      desc.anisotropyEnabled = cap > 1;
    }
  }
  // sasrt-nx (2026-11-11, port 75; its formats batch, row 38: renut_float32_point_filter): the Xenos cannot filter
  // 32-bit float textures and point-samples them whatever the sampler asks; the host filtered them when asked.
  if (banjo::renut_gpu::Float32PointFilterOn() && IsFloat32TextureFormat(fetch.Format())) {
    const bool asked = desc.minFilter == plume::RenderFilter::LINEAR || desc.magFilter == plume::RenderFilter::LINEAR ||
                       desc.mipmapMode == plume::RenderMipmapMode::LINEAR || desc.anisotropyEnabled;
    if (asked && banjo::renut_gpu::DiagFormatsOn()) {
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[formats] a 32-bit float texture (guest format {}) asked for filtering: point-sampled "
                  "(renut_float32_point_filter)", u32(fetch.Format()));
    }
    desc.minFilter = plume::RenderFilter::NEAREST;
    desc.magFilter = plume::RenderFilter::NEAREST;
    desc.mipmapMode = plume::RenderMipmapMode::NEAREST;
    desc.anisotropyEnabled = false;
    desc.maxAnisotropy = 1;
  }
  desc.minLOD = float(fetch.MinMipLevel());
  desc.maxLOD = fetch.MipFilter() == TextureFilter::BaseMap ? float(fetch.MinMipLevel())
                                                            : float(fetch.MaxMipLevel());
  desc.mipLODBias = float(fetch.LodBias()) / 32.0f;  // MipMapLodBias stores bias * 32
  // A resolve destination with host levels (HostTexture::extra_levels) has
  // the guest's one level: a filtered fetch reaches the host level whose
  // texel is the guest's, blending between them; a point fetch stays at the
  // guest texel it hits.
  if (lod_scale.Factor() > 1.0f) {
    desc.minLOD = 0.0f;
    if (desc.minFilter == plume::RenderFilter::LINEAR) {
      desc.maxLOD = std::log2(lod_scale.Factor());
      desc.mipmapMode = plume::RenderMipmapMode::LINEAR;
    } else {
      desc.maxLOD = 0.0f;
    }
  }
  // BorderColor stores 0 for a zero colour and 1 (white) for any other.
  switch (fetch.BorderColor()) {
  case 1:
    desc.borderColor = plume::RenderBorderColor::OPAQUE_WHITE;
    break;
  case 0:
    desc.borderColor = plume::RenderBorderColor::TRANSPARENT_BLACK;
    break;
  default:
    desc.borderColor = plume::RenderBorderColor::OPAQUE_BLACK;
    break;
  }

  uint64_t key = uint64_t(desc.addressU) | uint64_t(desc.addressV) << 4 |
                 uint64_t(desc.addressW) << 8 | uint64_t(desc.magFilter) << 12 |
                 uint64_t(desc.minFilter) << 14 | uint64_t(desc.mipmapMode) << 16 |
                 uint64_t(desc.maxAnisotropy) << 18 | uint64_t(fetch.MinMipLevel()) << 24 |
                 uint64_t(fetch.MaxMipLevel()) << 28 | uint64_t(fetch.MipFilter()) << 32 |
                 uint64_t(uint32_t(fetch.LodBias()) & 0x3FF) << 34 | uint64_t(desc.borderColor) << 44 |
                 uint64_t(lod_scale.code) << 48;
  // Port 482 (sd_renut_scale_ratio_keys): a scaled LOD's sampler by its ratio as well (see g_scaled_samplers).
  const uint64_t scaled_ratio = (ScaleRatioKeysOn() && lod_scale.Factor() > 1.0f) ? lod_scale.Ratio() : 0;
  if (scaled_ratio) {
    auto found = g_scaled_samplers.find(ScaledSamplerKey{key, scaled_ratio});
    if (found != g_scaled_samplers.end())
      return found->second;
  } else {
    auto it = g_samplers.find(key);
    if (it != g_samplers.end())
      return it->second;
  }
  // Port 482: no slot for this ratio: this key's sampler made at another ratio, as the code alone gave, if there is one.
  auto made_at_another_ratio = [&](uint32_t otherwise) {
    if (scaled_ratio) {
      auto any = g_scaled_any.find(key);
      if (any != g_scaled_any.end())
        return any->second;
    }
    return otherwise;
  };

  auto &s = State();
  // vivapinata-nx (2026-11-03): a family of kSamplerVariants consecutive slots: the fetch constant's sampler, then the same with
  // the filters a texture fetch can name over it (XenosRecomp adds the number to the sampler word): 1 linear, 2 point, 3 point
  // with point mips, 4 linear with point mips. Nothing on the draw path changes: the word stays the fetch constant's.
  uint32_t slot = UINT32_MAX;
  for (uint32_t i = kFirstDynamicSamplerSlot; i + kSamplerVariants <= kSamplerDescriptorCount; i += kSamplerVariants) {
    if (!s.sampler_slot_used[i]) {
      slot = i;
      break;
    }
  }
  if (slot == UINT32_MAX) {
    static bool logged = false;
    if (!logged) {
      RGPU_WARN("Sampler table full; falling back to linear clamp");
      logged = true;
    }
    return made_at_another_ratio(kLinearClampSamplerSlot);  // port 482
  }
  auto sampler = s.device->createSampler(desc);
  if (!sampler)
    return made_at_another_ratio(kLinearClampSamplerSlot);  // port 482
  // Port 954 (hydro-thunder-nx): the sampler census above reports the guest's requests, before the AF floor and the format
  // checks; this is what was made (renut_diag_formats, the first four).
  if (min_anisotropy > 1 && desc.anisotropyEnabled && banjo::renut_gpu::DiagFormatsOn()) {
    static unsigned logged = 0;
    if (logged++ < 4)
      RGPU_INFO("[formats] sampler {} created with {}x AF (guest format {}, mips {}..{})", slot, desc.maxAnisotropy,
                u32(fetch.Format()), fetch.MinMipLevel(), fetch.MaxMipLevel());
  }
  s.sampler_slot_used[slot] = true;
  s.sampler_set->setSampler(slot, sampler.get());
  for (uint32_t v = 1; v < kSamplerVariants; ++v) {
    plume::RenderSamplerDesc d = desc;
    const bool linear = v == 1 || v == 4;
    d.magFilter = d.minFilter = linear ? plume::RenderFilter::LINEAR : plume::RenderFilter::NEAREST;
    if (v >= 3)
      d.mipmapMode = plume::RenderMipmapMode::NEAREST;
    if (!linear) {
      d.anisotropyEnabled = false;
      d.maxAnisotropy = 1;
      if (lod_scale.Factor() > 1.0f)
        d.maxLOD = 0.0f;  // as above: a point fetch stays at the guest texel it hits
    }
    auto variant = s.device->createSampler(d);
    s.sampler_set->setSampler(slot + v, variant ? variant.get() : sampler.get());
    if (variant)
      g_sampler_objects.push_back(std::move(variant));
  }
  g_sampler_objects.push_back(std::move(sampler));
  if (scaled_ratio) {  // port 482
    g_scaled_samplers.emplace(ScaledSamplerKey{key, scaled_ratio}, slot);
    const bool first_of_key = g_scaled_any.emplace(key, slot).second;
    static uint32_t remade = 0;
    if (!first_of_key && (remade < 4 || (remade & (remade - 1)) == 0))
      RGPU_INFO("[renut] sd_renut_scale_ratio_keys: a resolve destination's sampler made again for code {} at {}/{} "
                "({} so far; the code alone would have reused one made at another ratio)",
                lod_scale.code, uint32_t(scaled_ratio >> 32), uint32_t(scaled_ratio), remade + 1);
    if (!first_of_key)
      ++remade;
  } else {
    g_samplers.emplace(key, slot);
  }
  return slot;
}

} // namespace

// S4ep2-XBLA-nx (s4ep2_frame_capture): the texture that owns a bindless slot, and what the slot shows of it (draw.cpp's
// capture names every sampled slot by its owner). A walk over every texture: a capture frame only.
HostTexture *S4TextureBySlotLocked(uint32_t slot, const char **what) {
  for (auto &[va, t] : g_textures) {
    if (!t)
      continue;
    if (t->slot == slot) {
      *what = "texture";
      return t.get();
    }
    if (t->level0_slot == slot) {
      *what = "texture level 0 view";
      return t.get();
    }
    if (std::find(std::begin(t->level_slots), std::end(t->level_slots), slot) != std::end(t->level_slots)) {
      *what = "texture host level view";  // port 1309
      return t.get();
    }
    for (const auto &v : t->swizzle_views)
      if (v.slot == slot) {
        *what = "texture swizzle view";
        return t.get();
      }
    for (const auto &v : t->words_views)
      if (v.slot == slot) {
        *what = "depth words view";
        return t.get();
      }
    if (t->words && t->words->slot == slot) {
      *what = "depth words";
      return t.get();
    }
  }
  return nullptr;
}

// The resolve destination a texture header's memory is (by its base page), for the capture's after-resolve image.
HostTexture *S4ResolveTargetByPageLocked(uint32_t base_page) {
  HostTexture *const *latest = g_resolve_targets.find(base_page);
  return latest ? *latest : nullptr;
}

} // namespace renut::gpu
