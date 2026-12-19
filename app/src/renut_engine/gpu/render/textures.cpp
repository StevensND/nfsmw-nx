/**
 * @file    gpu/render/textures.cpp
 */
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/render/resolved_va_table.h"  // port 618
#include "renut_engine/gpu/render/untile_row.h"  // port 530
#include "renut_engine/gpu/render/alt_resolve_rule.h"  // port 972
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

namespace renut::gpu {

// Port 482: sd_renut_scale_ratio_keys, latched.
bool ScaleRatioKeysOn() {
  static std::atomic<int8_t> on_latch{0};
  return ::rex::LatchedFlag(on_latch, [] { return bool(REXCVAR_GET(sd_renut_scale_ratio_keys)); });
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

TextureMemo &TextureMemoFor(u32 texture_va) {
  return g_texture_memo[(texture_va * 0x9E3779B1u) >> (32 - kTextureMemoBits)];
}

// g_textures[texture_va], through the memo.
std::unique_ptr<HostTexture> &TextureSlot(u32 texture_va) {
  TextureMemo &memo = TextureMemoFor(texture_va);
  if (memo.slot && memo.va == texture_va)
    return *memo.slot;
  auto &slot = g_textures[texture_va];
  memo = {texture_va, &slot};
  return slot;
}
// Depth resolve destinations with guest words, by base address (4 KB pages).
std::unordered_map<u32, HostTexture *> g_depth_words;
// The last resolve destination into each base address (4 KB pages): D3D
// textures are views of memory, and a game may resolve through one header and
// sample the same memory through another.
std::unordered_map<u32, HostTexture *> g_resolve_targets;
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
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-10-20): checks in a row with the same content that make a linear texture
// lock-driven (NFSMW writes its textures between LockRect and Unlock: the layer's hook marks them; the console's
// profile had ~20 % of the render thread in ContentHash before).
constexpr uint32_t kIgualesParaVigilar = 4;
#endif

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
plume::RenderComponentMapping SwizzleMapping(u32 swizzle, bool swap_red_blue,
                                             plume::RenderFormat format) {
  static std::atomic<int8_t> two_component_on_latch{0};  // port 459: latched without a guard  // port 418
  const bool two_component_on = ::rex::LatchedFlag(two_component_on_latch, [&] { return bool(REXCVAR_GET(renut_two_component_swizzle)); });
  const bool single = SingleComponent(format);
  const bool two = two_component_on && !single && TwoComponent(format);
  auto component = [&](uint32_t c) {
    uint32_t source = (swizzle >> (c * 3)) & 7;
    if (single && source < 4)
      source = 0;
    else if (two && (source == 2 || source == 3))
      source = 1;
    else if (swap_red_blue && (source == 0 || source == 2))
      source ^= 2;
    return ViewSwizzle(source);
  };
  return plume::RenderComponentMapping(component(0), component(1), component(2), component(3));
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
uint32_t SlotForSwizzle(HostTexture &t, u32 swizzle, bool srgb = false) {
  if ((!srgb && swizzle == t.view_swizzle) || !t.texture)
    return t.slot;
  const u32 key = srgb ? ((swizzle & 0xFFFu) | 0x1000u) : swizzle;
  for (const HostTexture::SwizzleView &v : t.swizzle_views) {
    if (v.swizzle == key)
      return v.slot;
  }
  plume::RenderTextureViewDesc desc = t.view_desc;
  if (srgb)  // dmc_devil-nx: an RGBA8 / BGRA8 one's with dmc_renut_hw_srgb_rgba8 (UNKNOWN otherwise)
    desc.format = DmcRgba8SrgbFormat(t.host_format) != plume::RenderFormat::UNKNOWN ? DmcRgba8SrgbFormat(t.host_format)
                                                                                     : SrgbFormatFor(t.host_format);
  desc.componentMapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format);
  HostTexture::SwizzleView v;
  v.swizzle = key;
  v.view = t.texture->createTextureView(desc);
  if (!v.view)
    return t.slot;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return t.slot;
  }
  Video::SetTextureSlotLocked(v.slot, t.texture.get(), v.view.get());
  g_slot_owner[v.slot] = {&t, swizzle};  // tekken6-nx (2026-11-25)
  t.swizzle_views.push_back(std::move(v));
  return t.swizzle_views.back().slot;
}

// Where a texture's guest data is depends only on the fetch constant bits in
// t.desc, so it is worked out once per texture.
void KnowGuestExtent(const TextureFetch &fetch, HostTexture &t) {
  if (!t.sample_known) {
    TextureGuestExtent(fetch, t.sample_pages, t.sample_sizes);
    t.sample_known = true;
  }
}

// pgr3-nx (2026-12-03; Admiralty Arch at a restart's
// countdown, a frame or two): the game draws a building whose texture its stream is still reading in the background
// (pgr3_io_async_min_kb); the Xbox 360's GPU reaches the draw a frame later, the read done, while the render thread
// takes it at once and read the texture before its bytes came (zeros: magenta through PGR3's colour encoding) until
// the read marked the pages and the next check uploaded it again. A read still in flight over the texture's guest
// extent is waited for first (rex/kernel/xboxkrnl/io_hooks.h; one atomic load when none is in flight, the common case;
// at most 150 ms, then as before). Before an upload reads the bytes and before a check hashes them.
void WaitStreamReadsLocked(HostTexture &t) {
  for (u32 i = 0; i < 2; ++i) {
    if (t.sample_pages[i] && t.sample_sizes[i])
      rex::kernel::xboxkrnl::WaitAsyncReadsOver(t.sample_pages[i] << 12, t.sample_sizes[i], 150);
  }
}

// The ends SampleHash reads of a region, and the spans between them.
constexpr uint32_t kSampleEndBytes = 256;
constexpr uint32_t kSampleProbes = 8;
constexpr uint32_t kSampleProbeBytes = 64;

// Cheap content fingerprint of a tiled texture: the first and last 256 bytes
// of the base level and of the mip chain, and spans spread through each. The
// game streams textures into memory another one used, with the same header
// (format, size, address): masks that are white at the edges (the hill's
// blend mask after the clearing's ring stencil) have the same ends, so the
// ends alone kept the old texture. Every bound texture is checked each frame
// and its guest memory is mostly out of the cache, so the cost is the lines
// read: eight spans, gathered and hashed at once. (32 spans hashed one at a
// time were a tenth of the render thread.)
uint64_t SampleHash(const TextureFetch &fetch, HostTexture &t) {
  KnowGuestExtent(fetch, t);
  alignas(64) uint8_t gathered[2 * (2 * kSampleEndBytes + kSampleProbes * kSampleProbeBytes)];
  uint32_t at = 0;
  for (u32 i = 0; i < 2; ++i) {
    const uint32_t page = t.sample_pages[i], size = t.sample_sizes[i];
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

// Fingerprint of every guest byte of a texture, for the CPU-written linear
// ones, whose writes land anywhere: N&B's font cache (FontCache.cpp,
// sub_82BEB798) inflates each new glyph into its cell of a 1920x1920 texture
// between D3DLineTexture_LockRect and D3DArrayTexture_UnlockRect.
uint64_t ContentHash(const TextureFetch &fetch, HostTexture &t) {
  KnowGuestExtent(fetch, t);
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
bool ExtentClean(HostTexture &t, uint64_t proven) {
  bool clean = proven != UINT64_MAX;
  for (u32 i = 0; i < 2; ++i) {
    if (t.sample_pages[i] && t.sample_sizes[i])
      clean &= GuestRangeCardsClean(GuestPhysicalPtr<const u8>(t.sample_pages[i] << 12), t.sample_sizes[i], proven);
  }
  return clean;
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
  static const bool on = REXCVAR_GET(renut_lock_scan_since);
  return on && banjo::renut_gpu::g_ab_off_plain != 512;
}

// Port 407: whether a lock since the texture's last check overlapped its guest extent; takes the current serial. A
// lock more than 64 locks old is not seen (the ring is that long): its texture was checked since, or the sampled hash
// decides as before.
bool LockedSinceCheck(HostTexture &t) {
  const uint64_t now = g_lock_serial.load(std::memory_order_acquire);
  if (now == t.lock_seen)
    return false;
  const uint64_t seen = t.lock_seen;
  t.lock_seen = now;
  // pgr4-nx (2026-12-08, the 16.5 ms goal; renut_lock_scan_since, A/B 512): only the slots of the serials since 'seen'
  // (serial s is in slot s & 63; a slot holding another serial, or 0 while it is written, is one the whole scan skips
  // too): a texture's first check after any lock read all 64 slots' atomics, at every texture's first check of a frame
  // the game locked anything in. The same ranges are tested.
  if (LockScanSinceOn()) {
    for (uint64_t s = std::max<uint64_t>(seen, now >= 64 ? now - 64 : 0) + 1; s <= now; ++s) {
      const LockRange &r = g_lock_ranges[s & 63];
      if (r.serial.load(std::memory_order_acquire) != s)
        continue;
      const uint32_t first = r.first.load(std::memory_order_relaxed), end = r.end.load(std::memory_order_relaxed);
      for (u32 i = 0; i < 2; ++i) {
        const uint32_t a = t.sample_pages[i] << 12, n = t.sample_sizes[i];
        if (n && a < end && first < a + n)
          return true;
      }
    }
    return false;
  }
  for (const LockRange &r : g_lock_ranges) {
    const uint64_t serial = r.serial.load(std::memory_order_acquire);
    if (serial <= seen || serial > now)
      continue;
    const uint32_t first = r.first.load(std::memory_order_relaxed), end = r.end.load(std::memory_order_relaxed);
    for (u32 i = 0; i < 2; ++i) {
      const uint32_t a = t.sample_pages[i] << 12, n = t.sample_sizes[i];
      if (n && a < end && first < a + n)
        return true;
    }
  }
  return false;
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

// Whether a texture's check hashes it whole although its caller asked for the sampled hash (port 529).
bool WholeHash3D(const TextureFetch &fetch, const HostTexture &t) {
  static const bool on = REXCVAR_GET(mw3_texture_3d_whole_hash);
  // nfsmw-nx (2026-12-19): with the store cards, every other texture too: the hash is taken only when a page of its
  // extent was written (about 120 checks a second in NFSMW), so the whole bytes cost little. The sampled hash kept the
  // previous course's route on the track selection map: 214 of the game's 297 track maps (1024x1024 DXT1, loaded one
  // after another into the same memory) have the same ends and probes.
  return on && !t.gpu_written &&
         (banjo::renut_gpu::StoreCardsOn() || (fetch.Dimension() == TextureDimension::Tex3D && t.mip_levels == 1));
}

// The content check's hash (SampleHash of a tiled texture, ContentHash of a linear one), or the last one taken when
// the cards prove the bytes unchanged since: then the bytes are those hashed, and so would the hash be.
uint64_t CheckedHash(const TextureFetch &fetch, HostTexture &t, bool sampled) {
  KnowGuestExtent(fetch, t);
  if (sampled && WholeHash3D(fetch, t)) [[unlikely]]
    sampled = false;  // port 529: the whole extent, as a linear texture's (the lock path below has nothing to add)
  const bool cards = banjo::renut_gpu::StoreCardsOn();
  if (sampled && LockWholeHash() && LockedSinceCheck(t)) [[unlikely]] {  // port 407: a CPU lock wrote it: the whole hash
    // Port 447 (2026-11-30): port 407 returned the whole hash here, which
    // the callers compare with the sampled hash they keep (content_hash): never equal, so every lock uploaded the
    // texture, changed or not, and the next check (a sampled hash against the whole one now kept) uploaded it again.
    // Now the whole hash is kept beside it (lock_whole_hash): the bytes the same as at the last lock check, nothing
    // more is uploaded than the sampled hash asks for; else the callers are made to upload (content_hash moved off the
    // sampled hash returned). The sampled hash stays what the callers keep. renut_lock_check_kept off: as port 407.
    static std::atomic<int8_t> kept_latch{0};  // port 459: latched without a guard
    const bool kept = ::rex::LatchedFlag(kept_latch, [&] { return bool(REXCVAR_GET(renut_lock_check_kept)); });
    if (kept) {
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
      t.hash_interval = cards ? CardsInterval() : UINT64_MAX;
      const uint64_t n = g_lock_checks[0] + g_lock_checks[1];
      if ((n & (n - 1)) == 0 || (n & 0xFFFu) == 0)
        RGPU_INFO("[renut] texture checks after a CPU lock (renut_lock_whole_hash): {} with the bytes as at the last "
                  "one (no upload asked), {} changed or first (uploaded)", g_lock_checks[0], g_lock_checks[1]);
      return hash;
    }
    sampled = false;
    t.hash_interval = UINT64_MAX;  // no card proof for this check
  }
  if (cards && ExtentClean(t, t.hash_interval)) {
    t.hash_interval = CardsInterval();
    // The bytes the hash would have read: all of a linear texture; SampleHash's ends and spans of a tiled one.
    uint64_t bytes = 0;
    for (u32 i = 0; i < 2; ++i) {
      const uint32_t size = t.sample_pages[i] ? t.sample_sizes[i] : 0;
      if (!sampled) {
        bytes += size;
      } else if (size) {
        const uint32_t n = std::min<uint32_t>(size, kSampleEndBytes);
        bytes += 2 * n + (size > 2 * n + kSampleProbeBytes ? kSampleProbes * kSampleProbeBytes : 0);
      }
    }
    if (banjo::renut_gpu::StoreCardsVerifyOn()) {
      const uint64_t hash = sampled ? SampleHash(fetch, t) : ContentHash(fetch, t);
      if (hash != t.last_hash) {
        static uint32_t logged = 0;
        if (logged++ < 32)
          RGPU_WARN("[cards] texture {:08X} (physical {:08X}, {} bytes) changed under clean cards: a writer of guest "
                    "memory that marks none (banjo_renut_store_cards_verify)",
                    t.guest_va, t.sample_pages[0] << 12, bytes);
        banjo::renut_gpu::CountTextureCards(bytes, 3);
        t.last_hash = hash;
        return hash;
      }
    }
    banjo::renut_gpu::CountTextureCards(bytes, 0);
    g_refresh_kind = 2;  // pgr4-nx (renut_steady_census): proven by the cards
    return t.last_hash;
  }
  WaitStreamReadsLocked(t);  // pgr3-nx (2026-12-03): a stream read still writing it
  const uint64_t hash = sampled ? SampleHash(fetch, t) : ContentHash(fetch, t);
  t.last_hash = hash;
  t.hash_interval = cards ? CardsInterval() : UINT64_MAX;
  if (cards)
    banjo::renut_gpu::CountTextureCards(0, 1);
  return hash;
}

struct LevelSource {
  const uint8_t *base = nullptr;  // start of the level's storage (or its packed tail)
  uint32_t pitch_blocks = 0;      // blocks per row of the storage
  uint32_t height_blocks = 0;     // rows of blocks per depth slice (3D)
  uint32_t x_blocks = 0, y_blocks = 0, z_offset = 0;  // offset inside a packed tail
};

// Untiles/copies one subresource (level, slice) into 'dst' rows of host blocks.
// Tiled rows are copied a run of blocks at a time where the tiling keeps
// them together, as the game's UntileSurface does.
void ReadLevel(const TextureFormatInfo &info, const TextureFetch &fetch, const LevelSource &src,
               uint32_t blocks_w, uint32_t blocks_h, uint32_t depth, uint8_t *dst,
               uint32_t dst_row_pitch, uint32_t dst_slice_pitch) {
  const uint32_t gbpb = info.guest_block_bytes;
  const uint32_t hbpb = info.host_block_bytes;
  const uint32_t bpb_log2 = uint32_t(std::countr_zero(gbpb));
  const u32 endian = fetch.Endian();
  const bool is_3d = fetch.Dimension() == TextureDimension::Tex3D;
  const uint32_t run = is_3d ? 1 : TiledRunBlocks(bpb_log2);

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
  static const bool fused_on = REXCVAR_GET(mw3_untile_fused);
  if (fused_on && fetch.Tiled() && !is_3d && depth == 1 && src.z_offset == 0 &&
      info.conversion == TexelConversion::Copy && hbpb == gbpb && UntileRowFits(gbpb, endian, src.x_blocks)) {
    for (uint32_t y = 0; y < blocks_h; ++y)
      UntileSwapRow2D(src.base, src.pitch_blocks, src.x_blocks, y + src.y_blocks, gbpb, bpb_log2, endian, blocks_w,
                      dst + size_t(y) * dst_row_pitch);
    return;
  }
  static const bool staging_readable = !(IsVulkan() && REXCVAR_GET(renut_vulkan_upload_rows));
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
  static const bool on = REXCVAR_GET(banjo_renut_untile_helpers);
  if (!on || !LevelIsLarge(info, blocks_w, blocks_h, depth)) {
    ReadLevel(info, fetch, src, blocks_w, blocks_h, depth, dst, dst_row_pitch, dst_slice_pitch);
    return;
  }
  constexpr u32 kBands = 4 * UntileHelpers::kParts;
  std::atomic<u32> next{0};
  const std::function<void(u32)> part = [&](u32) {
    for (u32 k; (k = next.fetch_add(1, std::memory_order_relaxed)) < kBands;) {
      const uint32_t y0 = blocks_h * k / kBands, y1 = blocks_h * (k + 1) / kBands;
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
std::vector<PendingFill> g_pending_fills;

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

// Records the copies of every level into 't'. The guest data is read now, or
// when the command list is submitted if 'defer_read'.
bool Upload(HostTexture &t, const TextureFetch &fetch, bool defer_read) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kUpload);  // blur-nx (2026-11-17)
  KnowGuestExtent(fetch, t);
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
  for (uint32_t level = 0; level < t.mip_levels; ++level) {
    const uint32_t w = std::max(1u, t.width >> level);
    const uint32_t h = std::max(1u, t.height >> level);
    const uint32_t d = is_3d_data ? std::max(1u, t.depth >> level) : 1;
    const uint32_t blocks_w = (w + bs - 1) / bs;
    const uint32_t blocks_h = (h + bs - 1) / bs;

    // Where the level lives: base or mip memory, possibly inside the packed tail.
    const TextureLevelLayout layout = GetTextureLevelLayout(fetch, level);
    const uint32_t page = layout.page;
    if (!page)
      continue;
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
      UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(slice_pitch) * d, 512);
      if (!staging)
        return false;
      total_upload_bytes += uint64_t(slice_pitch) * d;
      auto *dst = static_cast<uint8_t *>(staging.cpu);
      if (defer_read)
        g_pending_fills.push_back({t.info, fetch, src, blocks_w, blocks_h, d, dst, row_pitch, slice_pitch});
      else
        ReadLevelParallel(t.info, fetch, src, blocks_w, blocks_h, d, dst, row_pitch, slice_pitch);  // port 171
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
  static const bool dest_levels = REXCVAR_GET(nier_resolve_dest_levels);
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
  static const bool pool = REXCVAR_GET(blur_renut_texture_pool);
  t.pool_texture = nullptr;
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
  view_desc.componentMapping = SwizzleMapping(fetch.Swizzle(), swap_red_blue, format);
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
  g_slot_owner[t.slot] = {&t, t.view_swizzle};  // tekken6-nx (2026-11-25)
  return true;
}

void MaskedDesc(const TextureFetch &fetch, u32 out[6]) {
  for (int i = 0; i < 6; ++i)
    out[i] = fetch.dword[i] & kDescMask[i];
}

void Retire(HostTexture &t) {
  t.mips_pending = false;  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips): nothing reads them now
  ++g_texture_epoch;  // banjo-nx (CPU proposal 2)
  BumpTextureBindings(t);  // banjo-nx (2026-10-27)
  DepthHandOverForgetLocked(t);  // banjo-nx (2026-10-19, banjo_deko3d_depth_handover)
  CascadeLayersForgetTextureLocked(t);  // ssasr-nx (2026-12-01, ssasr_cascade_layers)
  if (t.slot != UINT32_MAX && t.slot != kInvalidDescriptor) {
    g_slot_owner.erase(t.slot);  // tekken6-nx (2026-11-25)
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
    g_slot_owner.erase(v.slot);  // tekken6-nx (2026-11-25)
    Video::FreeTextureSlotLocked(v.slot);
    Video::RetireLocked(std::move(v.view));
  }
  t.swizzle_views.clear();
  if (t.level0_slot != UINT32_MAX && t.level0_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.level0_slot);
  t.level0_slot = UINT32_MAX;
  Video::RetireLocked(std::move(t.level0_view));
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
    std::erase_if(g_depth_words, [&t](const auto &entry) { return entry.second == &t; });
  }
  if (t.render_target) {
    std::erase_if(g_resolve_targets, [&t](const auto &entry) { return entry.second == &t; });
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
}

// Two descriptions of the same data: the same memory, format, endianness, size
// and dimension (fetch dwords 1, 2 and the dimension in 5). Fetch constants of
// the same memory may still differ in pitch, swizzle or mip fields.
bool SameData(const u32 a[6], const u32 b[6]) {
  constexpr u32 kDimensionMask = 0x600u;  // fetch dword 5 bits 9-10
  return a[1] == b[1] && a[2] == b[2] && (a[5] & kDimensionMask) == (b[5] & kDimensionMask);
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
HostTexture *ResolvedAlias(u32 texture_va, const TextureFetch &fetch, const u32 desc[6]) {
  auto it = g_resolve_targets.find(fetch.BasePage());
  if (it == g_resolve_targets.end())
    return nullptr;
  HostTexture *resolved = it->second;
  if (resolved->guest_va == texture_va || !resolved->texture)
    return nullptr;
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
  auto it = g_depth_words.find(fetch.BasePage());
  if (it == g_depth_words.end())
    return nullptr;
  HostTexture *source = it->second;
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
  desc.componentMapping = SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format);
  HostTexture::WordsView v;
  v.swizzle = swizzle;
  v.view = source.words->texture->createTextureView(desc);
  if (!v.view)
    return UINT32_MAX;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return UINT32_MAX;
  }
  Video::SetTextureSlotLocked(v.slot, source.words->texture.get(), v.view.get());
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
  auto it = g_resolve_targets.find(fetch.BasePage());
  if (it == g_resolve_targets.end() || !it->second)
    return nullptr;
  HostTexture *source = it->second;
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
  static const bool on = REXCVAR_GET(spacemarine_renut_resolve_alt_cache);
  return on;
}

void UnlinkResolvePointersLocked(const HostTexture &t) {
  std::erase_if(g_resolve_targets, [&t](const auto &entry) { return entry.second == &t; });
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
  DepthHandOverForgetLocked(*slot);
  UnlinkResolvePointersLocked(*slot);
  if (TextureMemo &memo = TextureMemoFor(va); memo.va == va)
    memo = {};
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
    if (TextureMemo &memo = TextureMemoFor(va); memo.va == va)
      memo = {};
    if ((++g_rt_alt_taken & (g_rt_alt_taken - 1)) == 0)
      RGPU_INFO("[renut] {} alternate-format resolve destinations taken back, {} parked so far (spacemarine_renut_"
                "resolve_alt_cache)", g_rt_alt_taken, g_rt_alt_parked);
    return true;
  }
  return false;
}

// GetResolveTextureLocked; 'fetch' receives the header's fetch constant.
HostTexture *ResolveTarget(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                           const d3d::TextureFetchConstant *header_format, bool depth,
                           TextureFetch &fetch, uint32_t cover_pixels = 0) {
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
  fetch = TextureFetch::FromHeader(*header_format);
  if (!fetch.IsTexture())
    return nullptr;
  u32 desc[6];
  MaskedDesc(fetch, desc);

  auto &slot = TextureSlot(texture_va);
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
  static const bool probe_kept = REXCVAR_GET(sasrt_gpu_words_probe_kept);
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
  if (alt_eligible)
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
    static const int32_t carry_mode = REXCVAR_GET(sasrt_resolve_remake_carry);
    if (carry_mode > 0 && (depth || carry_mode >= 2) && slot->render_target && slot->texture &&
        slot->host_format == format && std::memcmp(slot->desc, desc, sizeof(desc)) == 0 && slot->resolves > 0 &&
        slot->dimension == TextureDimension::Tex2D && !slot->stacked && slot->mip_levels == 1 &&
        slot->extra_levels == 0)
      carry_from = std::move(slot);
    if (slot) {
      if (alt_eligible && slot->host_format != format)
        ParkAltResolveLocked(texture_va, slot);  // port 972 (slot is null after)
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
    // A depth destination has one component, which the swizzle places.
    if (!Create(*slot, fetch, true, format, !depth && (fetch.Swizzle() & 7) != 0, scale, !depth)) {
      RGPU_ERROR("Resolve destination {:08X}: {}x{} target creation failed", texture_va,
                 slot->width, slot->height);
      Retire(*slot);
      if (carry_from)  // sasrt-nx (2026-11-21; port 257)
        Retire(*carry_from);
      return nullptr;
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
        slot->resolves = carry_from->resolves;  // it holds what they wrote
      Retire(*carry_from);
      carry_from.reset();
    }
  }
  slot->gpu_written = true;
  NoteResolvedTextureVa(texture_va);  // port 618 (f3_resolve_lock_readback; nothing while it is off)
  slot->uploaded = true;
  slot->used_frame = g_frame;
  HostTexture *&entry = g_resolve_targets[fetch.BasePage()];
  if (entry != slot.get()) {
    static const bool keep_previous = REXCVAR_GET(sasrt_resolve_alias_previous);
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
    BumpTexturePage(fetch.BasePage());  // banjo-nx (2026-10-27)
  }
  return slot.get();
}

} // namespace

namespace {

// Marks the host textures of the resources unlocked since the last call.
// Unlocks of anything else (vertex buffers, textures never bound) are dropped.
void ApplyUnlocksLocked() {
  std::vector<u32> unlocked;
  {
    std::lock_guard lock(g_unlocked_mutex);
    if (g_unlocked.empty())
      return;
    unlocked.swap(g_unlocked);
  }
  for (u32 va : unlocked) {
    auto it = g_textures.find(va);
    if (it != g_textures.end() && it->second) {
      it->second->unlocked = true;
      it->second->unlock_frame = g_frame;
      it->second->lock_driven = true;
    }
  }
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
    g_pending_fills.push_back(
        {t.info, fetch, src, c.blocks_w, n, 1, static_cast<uint8_t *>(staging[i].cpu), c.row_pitch, c.row_pitch * n});
    const uint32_t dst_y = c.b0 * bs;
    const uint32_t level_alloc_w = std::max(1u, t.alloc_width >> c.level);
    const uint32_t level_alloc_h = std::max(1u, t.alloc_height >> c.level);
    const uint32_t copy_w = std::min(c.blocks_w * bs, level_alloc_w);
    const uint32_t copy_h = std::min(n * bs, level_alloc_h - dst_y);
    const uint32_t row_texels = c.row_pitch / t.info.host_block_bytes * bs;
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
  static const bool on = REXCVAR_GET(banjo_renut_dynamic_texture_rows);
  if (!on || !banjo::renut_gpu::StoreCardsOn() || banjo::renut_gpu::StoreCardsVerifyOn() || !t.uploaded ||
      t.read_interval == UINT64_MAX || !t.texture)
    return false;
  static const bool blocks = REXCVAR_GET(banjo_renut_dynamic_texture_rows_blocks);  // port 920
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
    g_pending_fills.push_back({t.info, fetch, src, t.width, n, 1, static_cast<uint8_t *>(staging[i].cpu), row_pitch,
                               row_pitch * n});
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
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_static_linear_textures)); }) &&
         !banjo::renut_gpu::StoreCardsOn();
}

void RefreshLinearLocked(HostTexture &t, const TextureFetch &fetch) {
  ApplyUnlocksLocked();
  auto upload = [&](uint64_t hash) {
    t.content_hash = hash;
    t.uploaded = Upload(t, fetch, true);
  };
  const bool verify_due = g_frame - t.verified_frame >= kLinearVerifyFrames;
  // banjo-nx (2026-10-19, render-thread proposal 1): every hash through CheckedHash (the cards).
  if (!t.uploaded) {
    upload(CheckedHash(fetch, t, false));
    t.verified_frame = g_frame;
  } else if (t.lock_driven) {
    const bool watched = g_frame - t.unlock_frame < kUnlockWatchFrames;
    if (t.unlocked) {
      upload(CheckedHash(fetch, t, false));
    } else if (watched || verify_due || LockTexturesAlwaysChecked()) {  // port 397: LockTexturesAlwaysChecked
      const uint64_t hash = CheckedHash(fetch, t, false);
      if (hash != t.content_hash) {
        upload(hash);
        t.lock_driven = watched;
#if defined(NFSMW_MOTOR_BASE)
        // nfsmw-nx (Deko3D-NFSMW's): changed without an Unlock: checked at every use, and never lock-driven again for
        // standing still (kIgualesParaVigilar).
        if (!watched) {
          t.sin_lock = true;
          t.iguales = 0;
        }
#endif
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
        ExtentClean(t, t.read_interval)) {
      banjo::renut_gpu::CountTextureCards(uint64_t(t.sample_sizes[0]) + t.sample_sizes[1], 2);
    } else if (!UploadDirtyRowsLocked(t, fetch)) {  // port 145 (banjo_renut_dynamic_texture_rows)
      t.uploaded = Upload(t, fetch, true);
    }
  } else {
    // Port 476: a steady texture's frames between its whole checks: the sampled hash only.
    const bool steady = t.linear_steady && SteadyLinearOn();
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
    if (!sampled_same) {
      const uint64_t hash = CheckedHash(fetch, t, false);
      if (hash != t.content_hash) {
        upload(hash);
        t.dynamic = ++t.changes >= kDynamicChanges;
        t.verified_frame = g_frame;
        if (t.linear_steady)
          ++g_steady_linear[2];
        t.linear_steady = false;  // port 476
        t.steady_checks = 0;
      } else {
        t.changes = 0;
#if defined(NFSMW_MOTOR_BASE)
        // nfsmw-nx (Deko3D-NFSMW's of 2026-10-20): the same in kIgualesParaVigilar checks in a row: lock-driven (uploaded
        // as soon as it is unlocked; checked every kLinearVerifyFrames in case the game wrote it without a lock).
        if (!t.sin_lock && ++t.iguales >= kIgualesParaVigilar) {
          t.lock_driven = true;
          t.unlock_frame = 0;
          t.verified_frame = g_frame;
        }
#endif
        if (!t.linear_steady && SteadyLinearOn() && ++t.steady_checks >= kSteadyChecks) {  // port 476
          t.linear_steady = true;
          t.steady_sample_hash = SampleHash(fetch, t);
        }
      }
    }
    const uint64_t n = g_steady_linear[0] + g_steady_linear[1];
    if (steady && (n & (n - 1)) == 0 && n >= 4096)
      RGPU_INFO("[renut] renut_static_linear_textures: {} checks of steady linear textures by their samples, {} by "
                "their whole hash, {} changes found",
                g_steady_linear[0], g_steady_linear[1], g_steady_linear[2]);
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
  static const bool on = REXCVAR_GET(banjo_renut_texture_park);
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
void KeepOldestForTable(std::vector<u32> &list) {
  static const bool lru = REXCVAR_GET(renut_texture_evict_lru);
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
void EvictIdleTexturesLocked() {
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
    if (t && t->gpu_written && keep_gpu_written)
      continue;  // banjo-nx: only the GPU has its content (banjo_renut_keep_gpu_written)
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
    ReleaseHostTextureLocked(va);
  }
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
void EvictColdTexturesLocked(uint64_t reserve, bool force = false) {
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
    if (t && t->gpu_written && keep_gpu_written)
      continue;
    const uint64_t limit = t && t->gpu_written ? kEvictIdleGpuFrames : cold_frames;
    if (!t || g_frame - t->used_frame >= limit)
      cold.push_back(va);
  }
  if (slots && !force)
    KeepOldestForTable(cold);  // port 599: the table only (slots is false whenever memory decided; force: every one)
  for (u32 va : cold) {
    if (auto it = g_textures.find(va); it != g_textures.end())
      CountRtRelease(it->second.get(), g_rt_released_cold);  // blur-nx (2026-11-17, audit #5)
    ReleaseHostTextureLocked(va);
  }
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

uint64_t g_texture_frame = 1;  // banjo-nx (2026-10-19): g_frame, read inline by TextureFrameLocked

uint64_t g_texture_epoch = 1;  // banjo-nx (2026-10-19, CPU proposal 2)
uint64_t g_layout_epoch = 1;   // banjo-nx (2026-10-26): see textures.h
uint64_t g_depth_epoch = 1;    // banjo-nx (2026-10-19, render-thread proposal 3)

void AdvanceTextureFrameLocked() {
  ++g_frame;
  g_texture_frame = g_frame;
  ApplyUnlocksLocked();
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

void NoteTextureLockRange(u32 resource, u32 guest_address, u32 size) {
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
  r.serial.store(serial, std::memory_order_release);
}

void NoteTextureUnlockRange(u32 resource) {
  if (!LockWholeHash())
    return;
  uint64_t best = 0;
  uint32_t first = 0, end = 0;
  for (const LockRange &r : g_lock_ranges) {
    const uint64_t serial = r.serial.load(std::memory_order_acquire);
    if (serial > best && r.resource.load(std::memory_order_relaxed) == resource) {
      best = serial;
      first = r.first.load(std::memory_order_relaxed);
      end = r.end.load(std::memory_order_relaxed);
    }
  }
  if (best && end > first)
    NoteTextureLockRange(resource, first, end - first);
}

void NoteTextureUnlocked(u32 resource_va, bool lock_range) {
  if (lock_range)  // port 459: only a texture's or surface's lock has a range (LockResource)
    NoteTextureUnlockRange(resource_va);  // port 407
  std::lock_guard lock(g_unlocked_mutex);
  g_unlocked.push_back(resource_va);
}

void FlushTextureFillsLocked() {
  for (const PendingFill &f : g_pending_fills) {
    ReadLevelParallel(f.info, f.fetch, f.src, f.blocks_w, f.blocks_h, f.depth, f.dst, f.row_pitch,
                      f.slice_pitch);  // port 171
  }
  g_pending_fills.clear();
}

// Port 618 (f3-nx v1.0.1, YottaImoto/F3NX 5c276b60, its textures.cpp; f3_resolve_lock_readback, off): the header
// addresses of the textures a resolve has written, for the game thread's lock check without the renderer's lock
// (d3d/hooks/resource.cpp: a lock of one reads its texels back first): resolved_va_table.h's lock-free table.
REXCVAR_DEFINE_BOOL(f3_resolve_lock_readback, false, "Renut",
                    "A CPU lock of a texture a resolve has written reads the resolved image back into guest memory "
                    "first, where the game reads it (Fallout 3's save thumbnails; f3-nx). Off: an early form was seen "
                    "with objects floating after autosaves in Fallout 3, and the read waits for the GPU")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
thumbnail::ResolvedVaTable<1024> g_resolved_vas;
}  // namespace
bool ResolveLockReadbackOn() {
  static const bool on = REXCVAR_GET(f3_resolve_lock_readback);
  return on;
}
void NoteResolvedTextureVa(u32 texture_va) {
  if (ResolveLockReadbackOn())
    g_resolved_vas.Note(texture_va);
}
bool MaybeResolvedTextureVa(u32 texture_va) { return ResolveLockReadbackOn() && g_resolved_vas.Maybe(texture_va); }
void ForgetResolvedTextureVa(u32 texture_va) { g_resolved_vas.Forget(texture_va); }

HostTexture *FindHostTextureLocked(u32 texture_va) {
  auto it = g_textures.find(texture_va);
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
  v.view = t.texture->createTextureView(desc);
  if (!v.view)
    return kInvalidDescriptor;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return kInvalidDescriptor;
  }
  Video::SetTextureSlotLocked(v.slot, t.texture.get(), v.view.get());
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
  static const bool on = REXCVAR_GET(renut_cube_twin);
  if (!on)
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
    view_desc.componentMapping = SwizzleMapping(owner->second.second, t.view_swap_red_blue, t.host_format);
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

void ReleaseHostTextureLocked(u32 texture_va) {
  DropAltResolveForVaLocked(texture_va);  // port 972
  // Port 614: a texture's own-address depth read (its slot | 2) goes with it.
  if (!(texture_va & 3))
    ReleaseHostTextureLocked(texture_va | 2);
  auto it = g_textures.find(texture_va);
  if (it == g_textures.end())
    return;
  Retire(*it->second);
  if (TextureMemo &memo = TextureMemoFor(texture_va); memo.va == texture_va)
    memo = {};
  g_textures.erase(it);
}

// banjo-nx (2026-10-19, banjo_deko3d_barrier_lean): a layout only read in, both sides: deko3d has no image layouts,
// and two reads need no ordering.
bool ReadOnlyLayout(plume::RenderTextureLayout layout) {
  return layout == plume::RenderTextureLayout::SHADER_READ || layout == plume::RenderTextureLayout::DEPTH_READ ||
         layout == plume::RenderTextureLayout::COPY_SOURCE || layout == plume::RenderTextureLayout::RESOLVE_SOURCE;
}

// Port 161 (from fnxf_xiii, its note of 2026-11-16; banjo_deko3d_vertex_texture_barrier): a texture made readable
// goes through a Fragments barrier (plume_deko3d): later draws' fragments wait, their VERTEX work does not, so a vertex
// shader that samples a texture written earlier in the frame (fnxf_xiii: FF XIII's flare samples the frame's linear
// depth, a resolve, 64 times around the light) could read it before the write had landed (the flare blinked at random).
// A draw whose vertex shader samples textures, after any GPU write since the last such barrier, gets a Primitives
// barrier (all earlier work finished) with the texture cache dropped. Pixel-shader reads keep the lighter barrier.
namespace {
uint64_t g_gpu_writes_since_vertex_barrier = 0;
bool WriteLayout(plume::RenderTextureLayout layout) {
  return layout == plume::RenderTextureLayout::COLOR_WRITE || layout == plume::RenderTextureLayout::DEPTH_WRITE ||
         layout == plume::RenderTextureLayout::COPY_DEST || layout == plume::RenderTextureLayout::RESOLVE_DEST ||
         layout == plume::RenderTextureLayout::GENERAL;
}
}  // namespace

void NoteGpuWriteLayoutLocked(plume::RenderTextureLayout layout) {
  if (WriteLayout(layout))
    ++g_gpu_writes_since_vertex_barrier;
}

void VertexTextureBarrierLocked() {
  static const bool on = REXCVAR_GET(banjo_deko3d_vertex_texture_barrier);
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
  ++g_layout_epoch;  // banjo-nx (2026-10-26)
  NoteGpuWriteLayoutLocked(layout);  // port 161 (banjo_deko3d_vertex_texture_barrier)
  if (IsDeko3D() && banjo::renut_gpu::Deko3DBarrierLeanOn() && ReadOnlyLayout(texture->layout) &&
      ReadOnlyLayout(layout)) {
    texture->layout = layout;
    return;
  }
  plume::RenderCommandList *cmd = Video::CommandListLocked();
  if (!cmd)
    return;
  const bool copy = layout == plume::RenderTextureLayout::COPY_DEST ||
                    layout == plume::RenderTextureLayout::COPY_SOURCE ||
                    layout == plume::RenderTextureLayout::RESOLVE_DEST;
  // sasrt-nx (2026-11-04, sasrt_deko3d_copy_wait): leaving a copy layout on deko3d is a copy-stage move too: plume
  // then emits DkBarrier_Full, the only barrier that waits for the copy engine (a fragment barrier drains the 3D
  // engine only, and the draw could sample a texture the engine was still writing).
  const bool from_copy = IsDeko3D() && banjo::renut_gpu::Deko3DCopyWaitOn() &&
                         (texture->layout == plume::RenderTextureLayout::COPY_DEST ||
                          texture->layout == plume::RenderTextureLayout::COPY_SOURCE ||
                          texture->layout == plume::RenderTextureLayout::RESOLVE_DEST ||
                          texture->layout == plume::RenderTextureLayout::RESOLVE_SOURCE);
  cmd->barriers(copy || from_copy ? plume::RenderBarrierStage::COPY : plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(texture->texture.get(), layout));
  texture->layout = layout;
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
    static const bool repeated = REXCVAR_GET(renut_two_component_swizzle);
    return repeated ? 0xFu : 0x3u;
  }
  return 0xFu;
}

TextureBinding BindTextureLocked(u32 texture_va, const TextureFetch &device_fetch, BindEffects *fx) {
  TextureBinding binding;
  binding.dimension = HostDimension(device_fetch);
  binding.slot = NullSlot(binding.dimension);
  if (!texture_va) {
    // sasrt-nx (2026-10-20, sasrt_renut_texture_fetch_only): a fetch constant set without SetTexture: its own texture,
    // keyed by its base address. renut-ultimate: bit 1 marks the key (a header's address has neither low bit; kameo-nx's
    // stacked views below use bit 0), bit 0 a stacked fetch (FillTextures' SampleAsStacked marks the device's copy).
    if (!device_fetch.IsTexture() || !banjo::renut_gpu::TextureFetchOnlyOn())
      return binding;
    // renut-ultimate (audit, 2026-11-07): bits 2-11 a hash of the data the fetch describes, so one page sampled as two
    // textures keeps both (with one key, each change between them made the texture again).
    u32 key_desc[6];
    MaskedDesc(device_fetch, key_desc);
    u32 key_hash = 0;
    for (const u32 word : key_desc)
      key_hash = (key_hash ^ word) * 0x9E3779B1u;
    texture_va = 2u | (device_fetch.Stacked() ? 1u : 0u) | (key_hash >> 22) << 2 | u32(device_fetch.BasePage()) << 12;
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
  if (device_fetch.IsTexture() && std::memcmp(fetch.dword, device_fetch.dword, sizeof(fetch.dword)) != 0) {
    u32 device_desc[6];
    MaskedDesc(device_fetch, device_desc);
    if (!SameData(desc, device_desc)) {
      static uint32_t logged = 0;
      if (logged++ < 16)
        RGPU_INFO("[flash] frame {}: texture {:08X} bound by the device's fetch constant: its header describes other "
                  "data (desc {:08X} {:08X} {:08X} vs the device's {:08X} {:08X} {:08X})",
                  g_frame, texture_va, desc[1], desc[2], desc[5], device_desc[1], device_desc[2], device_desc[5]);
      fetch = device_fetch;
      std::memcpy(desc, device_desc, sizeof(desc));
    } else {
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
      if (differ) {
        banjo::renut_gpu::CountHeaderDescDiffer(differ);
        if (fetch.Swizzle() != device_fetch.Swizzle())
          banjo::renut_gpu::CountDeviceSwizzle(uint32_t(g_frame));
        if (differ & 0x29u) {
          static uint32_t logged = 0;
          if (logged++ < 16)
            RGPU_INFO("[flash] frame {}: texture {:08X} sampled through the device's fetch constant{}: its header (same "
                      "data) is stale: dword0 {:08X}/{:08X} dword3 {:08X}/{:08X} dword5 {:08X}/{:08X} (header/device)",
                      g_frame, texture_va, banjo::renut_gpu::DeviceSwizzleOn() ? "" : " NOT (key off)", desc[0],
                      device_desc[0], desc[3], device_desc[3], desc[5], device_desc[5]);
          if (banjo::renut_gpu::DeviceSwizzleOn()) {
            fetch = device_fetch;
            std::memcpy(desc, device_desc, sizeof(desc));
          }
        }
      }
    }
  }
  const u32 swizzle = fetch.Swizzle();
  // banjo-nx (2026-10-20, SASRT's finding): Renut does not apply the fetch constant's exponent adjust (the result times
  // 2^adjust). Counted, so a log shows whether the game uses it (the "[renut] exponent adjust" line).
  if (const int adjust = fetch.ExpAdjust())
    banjo::renut_gpu::CountExpAdjust(adjust);
  if (HostTexture *resolved = ResolvedAlias(texture_va, fetch, desc)) {
    resolved->used_frame = g_frame;
    if (resolved->words) {
      banjo::renut_gpu::CountDepthFloatSampled();  // banjo-nx (2026-10-18): a depth resolve's float target sampled
      DepthResolveReadLocked(*resolved, 1);        // vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread)
    }
    FlushResolveMipsLocked(*resolved);  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips)
    TransitionTextureLocked(resolved, plume::RenderTextureLayout::SHADER_READ);
    if (fx) {
      fx->transition[0] = resolved;
      fx->float_sampled = resolved->words != nullptr;
    }
    binding.dimension = resolved->dimension;
    binding.slot = SlotForSwizzle(*resolved, swizzle);
    binding.host_format = resolved->words ? plume::RenderFormat::UNKNOWN : resolved->host_format;  // port 569
    binding.exp_offset = resolved->mua2_exp_offset;  // port 939 (mua2-nx, mua2_fixed16_snorm)
    // banjo-nx (2026-10-19, banjo_deko3d_depth_handover): its content where it is.
    if (resolved->handed_from || resolved->held_current) {
      const uint32_t handed = DepthHandOverSlotLocked(
          *resolved, SwizzleMapping(swizzle, resolved->view_swap_red_blue, resolved->host_format), fx);
      if (handed != UINT32_MAX) {
        binding.slot = handed;
        binding.host_format = plume::RenderFormat::UNKNOWN;  // port 569: another image's
      }
    }
    if (resolved->stacked) {  // ssasr-nx (2026-12-01, ssasr_cascade_layers): its slices in the cascades' array
      const uint32_t layered = CascadeLayersSlotLocked(
          *resolved, SwizzleMapping(swizzle, resolved->view_swap_red_blue, resolved->host_format), fx);
      if (layered != UINT32_MAX)
        binding.slot = layered;
    }
    binding.stacked = resolved->stacked;
    binding.scale = resolved->scale;
    binding.lod_scale = resolved->extra_levels ? resolved->scale : RenderScale{};
    return binding;
  }
  // A resolve destination sampled through a fetch constant that differs from
  // its header only in fields that leave the data alone (the mip range, say)
  // keeps what the resolve wrote.
  const auto other_data = [&](const HostTexture &t) {
    return std::memcmp(t.desc, desc, sizeof(desc)) != 0 && !(t.gpu_written && SameDataOrTwin(t.desc, desc)) &&
           !SignsOnly(t.desc, desc);  // sasrt-nx: SignsOnly
  };
  u32 slot_key = as_stacked ? texture_va | 1 : texture_va;  // kameo-nx (2026-11-03)
  // Port 614 (f3_depth_resolve_own_address_read): the depth resolve destination at this address read as 8_8_8_8 through
  // its words: a slot of its own (| 2), the destination kept. Texture headers are 4-byte aligned: bits 0 and 1 are free.
  static const bool own_address_read = REXCVAR_GET(f3_depth_resolve_own_address_read);
  if (own_address_read && !as_stacked && !(texture_va & 3)) {
    const std::unique_ptr<HostTexture> &own = TextureSlot(texture_va);
    if (own && own->gpu_written && own->words && other_data(*own) && DepthWordsSource(fetch) == own.get()) {
      slot_key = texture_va | 2;
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[depth read] texture {:08X}: its depth resolve ({}x{}) read as 8_8_8_8 through its own address: the "
                  "depth words, the resolve destination kept (f3_depth_resolve_own_address_read)", texture_va,
                  own->width, own->height);
    }
  }
  auto &slot = TextureSlot(slot_key);
  if (slot && other_data(*slot)) {
    // banjo-nx (2026-10-18, the one-frame colour flashes): a texture only the GPU has the content of, thrown away for a
    // fetch constant that reads the memory otherwise; the new one is filled from guest memory, which the resolve never
    // wrote (zero: green through the game's colour encoding on deko3d; stale on Vulkan).
    if (slot->gpu_written) {
      static uint32_t logged = 0;
      if (logged++ < 64)
        RGPU_WARN("[flash] frame {}: resolve destination {:08X} ({}x{} fmt {}) dropped for a fetch of other data "
                  "(desc {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} -> {:08X} {:08X} {:08X} {:08X} {:08X} {:08X})",
                  g_frame, texture_va, slot->width, slot->height, u32(slot->guest_format), slot->desc[0],
                  slot->desc[1], slot->desc[2], slot->desc[3], slot->desc[4], slot->desc[5], desc[0], desc[1], desc[2],
                  desc[3], desc[4], desc[5]);
    }
    // port 168 (banjo_renut_texture_park): kept a while for its content's return
    if (Parkable(*slot)) {
      ParkLocked(slot_key, slot);
    } else {
      Retire(*slot);
      slot.reset();
    }
  }
  // What a depth resolve wrote to the memory (only the GPU has it), which is
  // at the resolve's scale; guest data is at the guest size.
  HostTexture *depth_source = !(slot && slot->gpu_written) ? DepthWordsSource(fetch) : nullptr;
  if (depth_source) {
    EnsureDepthWordsLocked(*depth_source);  // banjo-nx (banjo_renut_depth_words_lazy)
    if (fx)
      fx->depth_source = true;  // banjo-nx (2026-10-19, render-thread proposal 3)
  }
  // asura-nx (asura_renut_stacked_resolve_alias): a stacked 2D array over a colour resolve destination's tiled 2D
  // slices (UE3's colour-grading LUT: a 16x512 resolve sampled as 16x16x16) is copied from the resolve, layer by
  // layer. None with the key off: everything below as before.
  HostTexture *stacked_source = AsuraStackedResolveAliasOn() && !depth_source && !(slot && slot->gpu_written)
                                    ? StackedResolveSource(fetch)
                                    : nullptr;
  if (stacked_source)
    stacked_source->has_stacked_alias = true;
  const RenderScale scale = depth_source     ? depth_source->scale
                            : stacked_source ? stacked_source->scale
                                             : RenderScale{};
  if (slot && !slot->gpu_written && slot->scale != scale) {
    Retire(*slot);
    slot.reset();
  }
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
       slot->view_swap_red_blue != stacked_source->view_swap_red_blue || slot->mip_levels != 1 ||
       slot->alloc_width != scale.Size(slot->width) || slot->alloc_height != scale.Size(slot->height))) {
    Retire(*slot);
    slot.reset();
  }
  if (!slot) {
    // banjo-nx (2026-10-18, the colour flashes): memory a resolve wrote, sampled as other data than the resolve's
    // (ResolvedAlias said no) and not as its depth words: this texture is made from guest memory, which only has what
    // the CPU wrote there.
    if (!depth_source && !stacked_source) {
      auto it = g_resolve_targets.find(fetch.BasePage());
      if (it != g_resolve_targets.end() && it->second && it->second->texture) {
        static uint32_t logged = 0;
        const HostTexture &r = *it->second;
        if (logged++ < 64)
          RGPU_WARN("[flash] frame {}: texture {:08X} (format {}) made from guest memory over resolve destination "
                    "{:08X} ({}x{} format {}; desc {:08X} {:08X} {:08X} vs {:08X} {:08X} {:08X})",
                    g_frame, texture_va, u32(fetch.Format()), r.guest_va, r.width, r.height, u32(r.guest_format),
                    r.desc[1], r.desc[2], r.desc[5], desc[1], desc[2], desc[5]);
        // Port 937 (mua2-nx, 2026-12-08, mua2_renut_lut_readback): a 2D colour resolve read as a 3D texture (MUA2's colour-grading
        // LUT) gets its resolves written back to guest memory, where this texture's uploads read them.
        if (fetch.Dimension() == TextureDimension::Tex3D && r.dimension == TextureDimension::Tex2D && !r.words)
          NoteLutAliasPage(it->first);
      }
    }
    slot = std::make_unique<HostTexture>();
    slot->guest_va = texture_va;
    std::memcpy(slot->desc, desc, sizeof(desc));
    if (!Create(*slot, fetch, false, stacked_source ? stacked_source->host_format : plume::RenderFormat::UNKNOWN,
                stacked_source ? stacked_source->view_swap_red_blue : false, scale)) {
      static uint32_t logged = 0;
      if (logged++ < 16) {
        RGPU_WARN("Texture {:08X}: format {} {}x{}x{} not supported", texture_va,
                  u32(fetch.Format()), slot->width, slot->height, slot->depth);
      }
      Retire(*slot);
      return binding;  // keep the entry so it is not retried every draw
    }
  }
  HostTexture &t = *slot;
  if (banjo::renut_gpu::ResolveTraceOn() && t.gpu_written && t.trace_frame != g_frame) {
    t.trace_frame = g_frame;  // banjo-nx (package 28): banjo_renut_diag_resolve_trace
    RGPU_INFO("[trace] sample resolved {:08X} ({}x{} levels {} fmt {})", texture_va, t.width, t.height,
              t.extra_levels ? 1 + t.extra_levels : 1, u32(t.host_format));
  }
  // One that could not be made is not marked used: it goes once idle, and the
  // next bind tries again (the bindless table may have room by then).
  if (!t.texture)
    return binding;
  t.used_frame = g_frame;

  if (depth_source && !t.gpu_written) {
    // banjo-nx (banjo_gpu_depth_words_view, package 28): the resolve's words themselves, not a copy. Port 614: a copy for
    // the read through the resolve's own address (slot_key | 2; FNV-NX 456df7cd: its console's GPU stalled right after
    // the first such read through the words' view).
    if (const uint32_t words_slot = (slot_key & 2) ? UINT32_MAX : WordsViewSlot(t, *depth_source, swizzle);
        words_slot != UINT32_MAX) {
      t.copied_resolve = 0;  // its own texture has not got them: copied in full if the view is not used later
      TransitionTextureLocked(depth_source->words.get(), plume::RenderTextureLayout::SHADER_READ);
      banjo::renut_gpu::CountDepthWords(true);
      if (fx) {
        fx->transition[0] = depth_source->words.get();
        fx->words_viewed = true;
      }
      if (banjo::renut_gpu::ResolveTraceOn() && t.trace_frame != g_frame) {
        t.trace_frame = g_frame;  // banjo-nx (2026-10-19): which resolves' words are read, by the view
        RGPU_INFO("[trace] sample depth words (view) {:08X} ({}x{}) from the resolve of {:08X}", texture_va, t.width,
                  t.height, depth_source->guest_va);
      }
      binding.dimension = t.dimension;
      binding.slot = words_slot;
      binding.stacked = false;
      binding.scale = t.scale;
      binding.lod_scale = RenderScale{};
      return binding;
    }
    banjo::renut_gpu::CountDepthWords(false);
    if (banjo::renut_gpu::ResolveTraceOn() && t.trace_frame != g_frame) {
      t.trace_frame = g_frame;  // banjo-nx (2026-10-18): which header samples a depth resolve's words
      RGPU_INFO("[trace] sample depth words {:08X} ({}x{}) from the resolve of {:08X}", texture_va, t.width, t.height,
                depth_source->guest_va);
    }
    CopyDepthWords(t, *depth_source);
  } else if (stacked_source && !t.gpu_written) {
    CopyStackedResolve(t, *stacked_source);  // asura-nx
  } else if (!t.gpu_written && t.checked_frame != g_frame) {
    t.checked_frame = g_frame;
    if (!fetch.Tiled()) {
      RefreshLinearLocked(t, fetch);
    } else {
      const uint64_t hash = CheckedHash(fetch, t, true);  // banjo-nx (2026-10-19, render-thread proposal 1)
      // port 168 (banjo_renut_texture_park): a parked texture of this address with this content goes back in place of
      // an upload (the slot then holds it; bound again from the top, where its check of this frame is already done)
      if ((!t.uploaded || hash != t.content_hash) && hash &&
          TakeParkedLocked(slot_key, slot, desc, hash))
        return BindTextureLocked(texture_va, device_fetch, fx);
      if (!t.uploaded || hash != t.content_hash) {
        t.content_hash = hash;
        t.uploaded = Upload(t, fetch, false);
      } else if (t.zero_levels && g_frame - t.zero_check_frame >= 8) {
        // dishonored-nx (2026-10-31, dishonored_renut_zero_level_recheck; port 104): a level was all zeros at the upload:
        // the whole data hashed, at most 24 textures a frame, uploaded again once it changed.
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
    }
    // banjo-nx (2026-10-19, the colour flash): a texture neither a resolve nor an upload filled is sampled with what
    // its new image's memory held (deko3d does not clear it).
    if (!t.gpu_written && !t.uploaded) {
      static uint32_t logged = 0;
      if (logged++ < 32)
        RGPU_WARN("[flash] frame {}: texture {:08X} ({}x{} format {}{}) sampled with nothing written to it (the "
                  "upload from guest memory failed)",
                  g_frame, texture_va, t.width, t.height, u32(fetch.Format()), fetch.Tiled() ? ", tiled" : "");
    }
  }
  if (t.words)
    DepthResolveReadLocked(t);  // vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread): before its transition
  FlushResolveMipsLocked(t);  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips)
  TransitionTextureLocked(&t, plume::RenderTextureLayout::SHADER_READ);
  if (t.words)
    banjo::renut_gpu::CountDepthFloatSampled();  // banjo-nx (2026-10-18): a depth resolve's float target sampled
  if (fx) {
    fx->transition[0] = &t;
    fx->float_sampled = t.words != nullptr;
    fx->slot_texture = !depth_source && !stacked_source;  // banjo-nx (2026-10-27): RefreshBindingLocked's
  }
  binding.dimension = t.dimension;
  const bool want_srgb = !(t.handed_from || t.held_current) &&
                         (WantHardwareSrgb(fetch, t.host_format) ||  // asura-nx
                          DmcWantHardwareSrgbRgba8(fetch, t, depth_source != nullptr, stacked_source != nullptr));
  binding.slot = SlotForSwizzle(t, swizzle, want_srgb);
  binding.hw_srgb = want_srgb && binding.slot != t.slot;
  binding.host_format = t.words ? plume::RenderFormat::UNKNOWN : t.host_format;  // port 569
  binding.exp_offset = t.mua2_exp_offset;  // port 939 (mua2-nx, mua2_fixed16_snorm)
  // banjo-nx (2026-10-19, banjo_deko3d_depth_handover): its content where it is.
  if (t.handed_from || t.held_current) {
    const uint32_t handed = DepthHandOverSlotLocked(
        t, SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format), fx);
    if (handed != UINT32_MAX) {
      binding.slot = handed;
      binding.hw_srgb = false;
      binding.host_format = plume::RenderFormat::UNKNOWN;  // port 569: another image's
    }
  }
  if (t.stacked) {  // ssasr-nx (2026-12-01, ssasr_cascade_layers): its slices in the cascades' array
    const uint32_t layered =
        CascadeLayersSlotLocked(t, SwizzleMapping(swizzle, t.view_swap_red_blue, t.host_format), fx);
    if (layered != UINT32_MAX)
      binding.slot = layered;
  }
  binding.stacked = t.stacked;
  binding.scale = t.scale;
  binding.lod_scale = t.extra_levels ? t.scale : RenderScale{};
  return binding;
}

uint32_t g_texture_page_epochs[kTextureEpochBuckets] = {};  // banjo-nx (2026-10-27): textures.h
uint64_t g_texture_bind_gen = 1;  // banjo-nx (2026-10-27, Phase A): textures.h
uint32_t g_texture_va_epochs[kTextureEpochBuckets] = {};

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
  static const bool on = REXCVAR_GET(renut_texture_check_ahead);
  return on && banjo::renut_gpu::g_ab_off_plain != 513;
}
// After texture 't' was checked (its extent known): kept in this frame's list; the next one's lines asked for.
void CheckAheadStep(HostTexture &t) {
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

bool RefreshBindingLocked(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRefreshBinding);  // blur-nx (2026-11-17)
  g_refresh_kind = 0;
  HostTexture *t = fx.transition[0];
  if (!t || fx.depth_source || fx.words_viewed || fx.handover_surface || fx.handover_image || fx.transition[1])
    return false;
  t->used_frame = g_frame;
  // A resolve's alias, or a texture the GPU wrote: BindTextureLocked checks nothing for them.
  if (!fx.slot_texture || t->gpu_written || t->checked_frame == g_frame)
    return true;
  // The fetch BindTextureLocked takes: the header's, or the device's where the header no longer describes the same
  // data or (banjo_renut_device_swizzle) differs in dwords 0, 3 or 5 (its logs and counters left out).
  // renut-ultimate (audit, 2026-11-07): a slot bound by its fetch constant alone (sasrt_renut_texture_fetch_only, address
  // 0) checks its content from the device's fetch, as its bind does.
  const auto *header = texture_va ? GuestPtr<const d3d::BaseTexture>(texture_va) : nullptr;
  if (!header && (texture_va || !banjo::renut_gpu::TextureFetchOnlyOn()))
    return false;
  TextureFetch fetch = header ? TextureFetch::FromHeader(header->Format) : device_fetch;
  if (!fetch.IsTexture() || fetch.BasePage() != device_fetch.BasePage())
    fetch = device_fetch;
  if (!fetch.IsTexture())
    return false;
  if (device_fetch.IsTexture() && std::memcmp(fetch.dword, device_fetch.dword, sizeof(fetch.dword)) != 0) {
    u32 desc[6], device_desc[6];
    MaskedDesc(fetch, desc);
    MaskedDesc(device_fetch, device_desc);
    if (!SameData(desc, device_desc)) {
      fetch = device_fetch;
    } else {
      u32 differ = 0;
      for (int i = 0; i < 6; ++i)
        differ |= desc[i] != device_desc[i] ? 1u << i : 0u;
      if ((differ & 0x29u) && banjo::renut_gpu::DeviceSwizzleOn())
        fetch = device_fetch;
    }
  }
  t->checked_frame = g_frame;
  if (!fetch.Tiled()) {
    g_refresh_kind = 1;
    RefreshLinearLocked(*t, fetch);
  } else {
    g_refresh_kind = 3;  // (CheckedHash makes it 2 when the cards prove the bytes)
    const uint64_t hash = CheckedHash(fetch, *t, true);
    if (!t->uploaded || hash != t->content_hash) {
      t->content_hash = hash;
      t->uploaded = Upload(*t, fetch, false);
      g_refresh_kind = 4;
    }
  }
  if (CheckAheadOn())
    CheckAheadStep(*t);  // pgr4-nx (A/B 513)
  return true;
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
  TextureFetch fetch;
  return ResolveTarget(texture_va, format, scale, header_format, false, fetch, cover_pixels);  // port 76 (212)
}

HostTexture *GetDepthResolveTextureLocked(u32 texture_va, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format) {
  TextureFetch fetch;
  HostTexture *t =
      ResolveTarget(texture_va, kDepthResolveFormat, scale, header_format, true, fetch);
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
  static const bool one_barrier = REXCVAR_GET(renut_resolve_mips_one_barrier);  // port 720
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
  return usage;
}

namespace {
uint32_t SamplerSlotUncached(const TextureFetch &fetch, RenderScale lod_scale);
} // namespace

uint32_t SamplerSlotLocked(const TextureFetch &fetch, RenderScale lod_scale) {
  // Every draw asks for each of its textures: remember the answer by the
  // fetch constant words the sampler state comes from (clamps in 0, filters,
  // anisotropy and LOD bias in 3, mip range in 4, border color in 5).
  struct Memo {
    bool valid = false;
    u32 words[4] = {};
    RenderScale lod_scale;
    uint32_t min_anisotropy = 1;
    // sasrt-nx (2026-11-11, port 75; its formats batch, row 38: renut_float32_point_filter): the format is not in the
    // words
    bool f32_point = false;
    uint64_t ratio = 0;  // port 482: lod_scale's ratio when sd_renut_scale_ratio_keys is on, else 0
    uint32_t slot = 0;
  };
  static Memo memo[256];
  const uint32_t min_anisotropy = MinAnisotropy();
  const u32 words[4] = {fetch.dword[0], fetch.dword[3], fetch.dword[4], fetch.dword[5]};
  // sasrt-nx (2026-11-11, port 75; its formats batch, row 38)
  const bool f32_point = banjo::renut_gpu::Float32PointFilterOn() && IsFloat32TextureFormat(fetch.Format());
  const uint64_t ratio = ScaleRatioKeysOn() ? lod_scale.Ratio() : 0;  // port 482
  Memo &entry = memo[(words[0] * 0x9E3779B1u ^ words[1] * 0x85EBCA6Bu ^ words[2] * 0xC2B2AE35u ^
                      words[3] ^ lod_scale.code * 0x27D4EB2Fu ^ (f32_point ? 0x5BD1E995u : 0u)) >> 24];
  if (entry.valid && entry.lod_scale == lod_scale && entry.min_anisotropy == min_anisotropy &&
      entry.f32_point == f32_point && entry.ratio == ratio && std::memcmp(entry.words, words, sizeof(words)) == 0)
    return entry.slot;
  const uint32_t slot = SamplerSlotUncached(fetch, lod_scale);
  entry.valid = true;
  std::memcpy(entry.words, words, sizeof(words));
  entry.lod_scale = lod_scale;
  entry.ratio = ratio;  // port 482
  entry.min_anisotropy = min_anisotropy;
  entry.f32_point = f32_point;  // sasrt-nx (2026-11-11, port 75; its formats batch, row 38)
  entry.slot = slot;
  return slot;
}

namespace {

// The sampler slot for the fetch constant's sampler state, created the first
// time it is asked for.
uint32_t SamplerSlotUncached(const TextureFetch &fetch, RenderScale lod_scale) {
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
  auto it = g_resolve_targets.find(base_page);
  return it != g_resolve_targets.end() ? it->second : nullptr;
}

} // namespace renut::gpu
