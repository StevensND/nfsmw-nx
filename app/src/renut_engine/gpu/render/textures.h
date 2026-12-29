/**
 * @file    gpu/render/textures.h
 * @brief   Host textures behind guest D3DBaseTextures, and host samplers.
 *
 * A texture is identified by its D3DBaseTexture VA (created or embedded in a
 * resource bundle) and described by the fetch constant in its own header.
 * The host copy is built from guest memory the first time the texture is
 * bound, untiled and converted, and rebuilt when the header describes other
 * data or a sampled content check sees the bytes change. Textures a Resolve
 * wrote into keep the GPU copy instead. All functions require State().mutex.
 */
#pragma once

#include "renut_engine/gpu/render/texture_int_rule.h"  // port 569: TextureIntHost

#include <atomic>  // port 1095: UnlockNotes
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>  // blur-nx (2026-11-17): ResolveRemakeReport
#include <vector>

#include <plume_render_interface.h>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/render/draw_epochs.h"  // port 1600: g_texture_frame, g_texture_epoch, g_layout_epoch, g_depth_epoch
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/render/pass_state.h"  // port 1628
#include "renut_engine/gpu/render/render_scale.h"
#include "renut_engine/gpu/render/resolve_alias_rule.h"  // port 1320
#include "renut_engine/gpu/render/resolve_memory_rule.h"  // port 2024 (tested: tools/tests/resolve_memory_test.py)
#include "renut_engine/gpu/render/texture_epoch_filter.h"  // port 1613 (tested: tools/tests/texture_epoch_filter_test.cpp)
#include "renut_engine/gpu/render/texture_layout.h"
#include "renut_engine/gpu/render/texture_pages_rule.h"  // tabletennis-nx (tested: tools/tests/texture_pages_rule_test.cpp)
#include "renut_engine/gpu/render/unhashed_upload_rule.h"  // port 1734 (tested: tools/tests/unhashed_upload_test.py)

namespace renut::gpu {

struct DepthImage;   // render/surfaces.h
struct HostSurface;

// Port 1623 (host code round, 2026-12-27): the fields a bind, a resolve and a hand-over read and write are on the record's first four
// lines, in that order: what it is and its image's shape (two lines), where its last resolve is (two). They lay on eight among the
// uploads', views' and words' fields, a trip to the memory each, for every resolve, image taken and first bind of a frame. The same
// fields, moved ('texture' now goes after every view of it). The content check's line (ports 1431, 1563) is as it was.
struct HostTexture {
  alignas(64) u32 guest_va = 0;
  u32 base_page = 0;  // banjo-nx (2026-10-27): its fetch constant's base page as made (BumpTextureBindings)
  u32 desc[6] = {};  // the header fetch constant bits that define the data
  uint32_t width = 0;       // guest size
  uint32_t height = 0;
  uint32_t alloc_width = 0;   // host texture size (block-aligned for BC, scaled)
  uint32_t alloc_height = 0;
  // Resolve destinations (and copies of a depth resolve's words): the host
  // texture is 'scale' times the guest width and height, the render
  // resolution of the targets resolved into it (ResolutionScale).
  RenderScale scale;
  plume::RenderFormat host_format = plume::RenderFormat::UNKNOWN;
  TextureDimension dimension = TextureDimension::Tex2D;
  uint32_t slot = UINT32_MAX;  // bindless texture slot
  // (the second line)
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t mip_levels = 1;
  uint32_t extra_levels = 0;  // (with mips_rect, below)
  // A stacked 2D texture: a host 2D array (every layer in every mip), though
  // the shaders fetch it with 3D fetches (dimension k3D).
  bool stacked = false;
  bool render_target = false;  // created as a color target (resolve destination)
  // Port 939 (mua2-nx, 2026-12-14, mua2_fixed16_snorm): the powers of two a fetch of it takes more in its exponent (5 + the
  // resolve's exponent bias: it holds a 16-bit fixed-point target's value / 32 as the target did). 0: none.
  int8_t mua2_exp_offset = 0;
  bool mips_pending = false;  // (with mips_rect, below)
  bool view_swap_red_blue = false;  // (with view_desc, below)
  // Port 1172 (mf2_nx; resolve_component_rule.h): the stored component the views read for X: 0, or what a resolve into an
  // 8-bit destination kept of its target (3 alpha, 2 blue).
  uint8_t view_x_source = 0;
  bool has_stacked_alias = false;  // (with color_resolve_seq, below)
  bool copied_back = false;  // port 1322 (with resolve_interval, below): and all of the last one was copied back to guest memory
  u32 view_swizzle = 0;  // (with view_desc, below)
  uint32_t depth = 1;       // 3D depth, or array slices (6 for cubes)
  GpuTextureFormat guest_format = GpuTextureFormat::Fmt8_8_8_8;
  uint32_t words_probe = 0;  // (with words_wanted, below)
  uint64_t resolves = 0;     // (with depth_framebuffer, below)
  std::unique_ptr<HostTexture> words;  // (with depth_framebuffer, below) a bare target: texture and layout

  // banjo-nx (2026-10-19, banjo_deko3d_depth_handover; render/draw.cpp, "Depth hand-over"): a depth resolve
  // destination whose content is not in 'texture' but in the image of the target it was resolved from (handed_from,
  // which has its generation and writes since), or in 'held' (that image, taken at the target's next whole clear;
  // held_current). 'held' stays as the image the target takes at the clear after.
  alignas(64) HostSurface *handed_from = nullptr;
  uint64_t handed_generation = 0;
  uint64_t handed_writes = 0;  // (HandedStamp, port 1179)
  std::shared_ptr<DepthImage> held;
  // banjo-nx (2026-10-19, banjo_renut_resolve_skip): the signature of the last resolve into it (render/draw.cpp), 0 once
  // anything else wrote it (an upload, a words copy).
  uint64_t resolve_signature = 0;
  bool held_current = false;
  // Port 1179: a draw has been given the target's image for this texture, so an answer kept from it may name that image.
  bool handed_bound = false;
  // kameo-nx (2026-11-03, banjo_deko3d_color_handover): the resolve left in that image is a colour resolve.
  bool handed_color = false;
  // Late depth resolves (renut_depth_resolve_late; render/draw.cpp): that image cannot be sampled for this texture (it is
  // multisampled, or larger): the resolve is drawn from it at the first read, and never when the next resolve comes first.
  // The size of the target it is of (guest pixels: handed_width, handed_height), for the image as a target again.
  bool handed_late = false;
  // Port 466 (2026-12-01, renut_handover_seed_dest; render/draw.cpp): 'texture' has been written by a resolve (copied,
  // drawn, or a left one drawn out). A colour resolve is left in a target's image only for such a destination, so one
  // that is lost shows what the destination held, never memory nothing wrote.
  bool handover_seeded = false;
  // Port 1067 (Street12-NX, 2026-12-26): its last colour resolve was left in a target's image and lost before it was drawn out:
  // 'texture' holds an older one, which a CPU read-back must not take for it. Until the next resolve.
  bool resolve_lost = false;
  // Port 1174 (mf2_nx, renut_resolve_cond_copy; render/draw.cpp, DrawHandedResolveLocked): a left resolve has been drawn out
  // into 'texture' for good, and: the last one drawn out may still be left out (the command list knows whether it is).
  bool cond_copy_seeded = false;
  bool cond_copy_open = false;
  // banjo-nx (2026-10-19, banjo_renut_depth_words_lazy): a depth resolve destination writes its words (the 8_8_8_8
  // view of its memory) only once something has read them, or in its first resolves (words_probe counts them);
  // words_current: the words are the last resolve's. The last resolve's source (its surface by generation, the writes
  // it had) and place, to write the words late from an unchanged source (EnsureDepthWordsLocked).
  bool words_wanted = false;
  bool words_current = true;
  // vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread; render/draw.cpp DepthResolveReadLocked): read,
  // something has sampled this depth resolve destination (its float or its words), or a destination at its address
  // before; skipped, its last resolve was left out (the last_* fields say from where and what).
  bool depth_read = false;
  bool depth_skipped = false;
  // asura-nx (asura_shadow_dirty_rect): the guest-pixel region (depth_resolved_x1 .., below) the last float-only ResolveDepth from
  // a tracked clear=1.0 depth target modified.
  bool depth_resolved_clean = false;
  // (the fourth line)
  uint64_t last_source_generation = 0;
  uint64_t last_source_writes = 0;
  int32_t last_src[4] = {};
  int32_t last_dest_x = 0, last_dest_y = 0;
  uint32_t handed_width = 0, handed_height = 0;
  // Port 1535 (renut_copy_shared_image): one more than the frame in which a draw last copied it over a whole target (0: none): the
  // resolves of a multisampled target into it go into an image the target of that copy can take.
  uint64_t exchange_frame = 0;

  // blur-nx (2026-11-17, audit #4, blur_renut_texture_pool): how Create made 'texture' (a render target only), and the
  // image it made, so Retire gives back to the pool only that image under that description.
  plume::RenderTextureDesc pool_desc{};
  const plume::RenderTexture *pool_texture = nullptr;
  TextureFormatInfo info;
  // extra_levels: host levels past the guest's one, for a scaled 2D color resolve
  // destination (UpdateResolveMipsLocked): its guest texel spans 'scale' host
  // texels, and these levels let a pass that samples it smaller (the game's
  // downsamples to quarter size and below) average what the guest texels
  // cover, as one guest bilinear tap does. Sampled up to LOD log2(scale).
  // banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips; from sa2-nx's sa2_renut_lazy_resolve_mips): the region of the
  // host levels still to be made from level 0. The resolves since they were last made widen it; the first read of the
  // levels (a bind) or other write of level 0 (an upload, a words copy) makes them (FlushResolveMipsLocked).
  plume::RenderRect mips_rect;
  // Level 0 without the fetch swizzle, which the levels are made from.
  std::unique_ptr<plume::RenderTextureView> level0_view;
  uint32_t level0_slot = UINT32_MAX;
  // Port 1309 (renut_resolve_mips_direct): each host level alone, as a draw's target and as the next level's source (0 unused).
  std::unique_ptr<plume::RenderTextureView> level_views[4];
  std::unique_ptr<plume::RenderFramebuffer> level_framebuffers[4];
  uint32_t level_slots[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
  // What 'view' was made with: the view and the fetch constant swizzle (view_swizzle) it
  // applies (view_swap_red_blue: X and Z exchanged for content stored so). Another fetch constant
  // over the same data may swizzle it otherwise (a depth resolve sampled for
  // its depth in W), and gets a view of its own (SlotForSwizzle).
  plume::RenderTextureViewDesc view_desc;
  struct SwizzleView {
    u32 swizzle = 0;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = UINT32_MAX;
  };
  std::vector<SwizzleView> swizzle_views;
  // tekken6-nx (2026-11-25): this 2D texture on all six faces of a cube, for shaders that sample it as a cube
  // (CubeTwinSlotLocked), and the content it was last copied for.
  std::unique_ptr<HostTexture> cube_twin;
  uint64_t cube_twin_content = UINT64_MAX;

  // pgr4-nx (2026-12-08, the 16.5 ms goal): what a tiled texture's content check reads and writes at the texture's
  // first use in a frame (RefreshBindingLocked, CheckedHash, ExtentClean, LockedSinceCheck: ~174k a 10 s in PGR4's
  // race), on one line, and on the next the lock serial and the layout (which every memo answer's transitions read):
  // they were spread over four lines, a miss each. The same fields, moved.
  // gpu_written: content comes from a Resolve, not guest memory. sample_known / sample_pages / sample_sizes: what
  // SampleHash / ContentHash read (the base level's and the mip chain's first page and extent in bytes, fixed by desc,
  // worked out at the first check). used_frame: the last frame it was bound or resolved into
  // (EvictIdleTexturesLocked). banjo-nx (2026-10-19, render-thread proposal 1, banjo_renut_store_cards): last_hash and
  // hash_interval, the last content check's hash and the card interval it was taken in (a check while no page of the
  // texture was written since reuses it).
  // Port 1431 (host code round, 2026-12-27): the lock serial and the layout are on this line too. Every check reads the
  // one and its caller the other just after it, from the next line, and half of CheckedHash's time on the console was that
  // miss. hash_interval and lock_seen are 32 bits wide for it: the pages' serials are (render/draw.cpp g_page_serial), so
  // a check compares no more of an interval, and its "never" (all ones) stays all ones.
  alignas(64) bool gpu_written = false;
  bool uploaded = false;
  bool sample_known = false;
  // Port 1547 (renut_alpha_proof): the least and the greatest alpha of its texels, all levels, as its last Upload read them (render/
  // alpha_rule.h); known only while nothing else has written 'texture' since. Port 1732: here, in this line's last free byte, as what most
  // textures' alpha is, so that a draw's proof needs no other line of the record: kAlphaHoles, from 0 to 1; kAlphaSolid, 1 everywhere;
  // kAlphaRange, alpha_lo and alpha_hi (below) say. Only ever one of the last three for a plain 2D texture.
  static constexpr uint8_t kAlphaHoles = 1, kAlphaSolid = 2, kAlphaRange = 3;
  uint8_t alpha_known = 0;
  uint32_t sample_pages[2] = {};
  uint32_t sample_sizes[2] = {};
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint64_t checked_frame = 0;
  uint64_t used_frame = 0;
  uint32_t hash_interval = UINT32_MAX;
  uint32_t lock_seen = 0;  // port 407: the CPU lock serial its last check saw (LockedSinceCheck)
  uint64_t last_hash = 0;
  uint64_t content_hash = 0;
  // (the next line)
  // The interval its last deferred upload read the guest bytes in (a dynamic texture is not uploaded again while none
  // was written since).
  uint64_t read_interval = UINT64_MAX;
  uint64_t lock_whole_hash = 0;   // port 447: the whole hash at its last check after a lock (renut_lock_check_kept)
  bool lock_whole_known = false;  // port 447: lock_whole_hash taken
  std::unique_ptr<TexturePages> page_hashes;  // tabletennis-nx (2026-12-29): made when its memory is first hashed whole
  uint64_t trace_frame = UINT64_MAX;  // banjo-nx: banjo_renut_diag_resolve_trace's frame
  // Linear (CPU-written) textures, see BindTextureLocked:
  bool unlocked = false;       // D3D::UnlockResource since the last check
  uint64_t unlock_frame = 0;   // frame of the last unlock
  bool lock_driven = false;    // written between Lock and Unlock (the font cache)
  bool dynamic = false;        // changes all the time (movie frames)
  uint32_t changes = 0;        // checks in a row that saw the content change
  uint64_t verified_frame = 0; // last periodic full check
  UnhashedUploads unhashed;    // ports 1734, 1735 (render/unhashed_upload_rule.h)
  // Port 476 (renut_static_linear_textures): whole-hash checks in a row that saw no change, whether it is steady now
  // (the sampled hash each frame, the whole one every 16th), and its sampled hash when it became steady.
  uint32_t steady_checks = 0;
  bool linear_steady = false;
  uint64_t steady_sample_hash = 0;
  // pgr4-nx (2026-12-08, A/B 513): its place in the content checks' order of frame 'check_order_frame'
  // (render/textures.cpp CheckAheadStep).
  uint32_t check_order = 0;
  uint64_t check_order_frame = 0;
  // dishonored-nx (2026-10-31, dishonored_renut_zero_level_recheck; port 104): a tiled texture with a level whose guest
  // data was all zeros at the upload. Its whole guest extent is hashed (zero_hash) every 8 frames (zero_check_frame)
  // until it changes, then uploaded again: SampleHash reads the ends and eight 64-byte probes, and a game's streaming
  // writes the small levels (the packed tail) between them after the texture was first bound.
  bool zero_levels = false;
  uint64_t zero_hash = 0;
  uint64_t zero_check_frame = 0;

  // Depth resolve destinations: the guest words the resolve wrote ('words'; see
  // shaders/host/depth_resolve.hlsli) and the framebuffer over both targets.
  // 'resolves' counts the resolves into it.
  std::unique_ptr<plume::RenderFramebuffer> depth_framebuffer;
  // dmc_devil-nx (dmc_gpu_depth_resolve_float_only_fb): the float target alone, made at its first resolve without words.
  std::unique_ptr<plume::RenderFramebuffer> dmc_depth_float_framebuffer;
  // ssasr-nx (2026-11-26, ssasr_depth_slice_direct): a stacked depth resolve destination's framebuffers for its slices
  // other than 0 (a view of that layer of 'texture', and 'words'), made at the first resolve into each; 'slice_images'
  // the two images they were made over (made again if either changes).
  std::vector<std::unique_ptr<plume::RenderTextureView>> slice_views;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> slice_framebuffers;
  const plume::RenderTexture *slice_images[2] = {};
  // banjo-nx (2026-10-18): a resolve destination as the target of DrawResolveCopy (draw.cpp), made at its first one.
  std::unique_ptr<plume::RenderFramebuffer> copy_framebuffer;
  // asura-nx (asura_renut_stacked_resolve_alias): a sequence bumped each time a color resolve writes this
  // destination, and whether a stacked 2D array texture aliases its tiled slices (textures.cpp
  // StackedResolveSource); the stacked texture's per-layer views and framebuffers for the copy draw.
  uint64_t color_resolve_seq = 0;
  std::vector<std::unique_ptr<plume::RenderTextureView>> stacked_layer_views;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> stacked_layer_framebuffers;
  // Port 1320 (renut_reinterpreted_resolves): the guest texels its colour resolves wrote, and the store cards' interval after the
  // last (UINT64_MAX: none).
  ResolvedArea resolved_area;
  uint64_t resolve_interval = UINT64_MAX;
  ResolveRest rest;  // port 2024 (render/resolve_memory_rule.h)
  int32_t depth_resolved_x1 = 0, depth_resolved_y1 = 0, depth_resolved_x2 = 0, depth_resolved_y2 = 0;
  // A texture over a depth resolve's memory: the resolve its words were
  // copied from last.
  uint64_t copied_resolve = 0;
  // banjo-nx (banjo_gpu_depth_words_view, package 28): views of 'words' that the textures over the resolve's memory
  // sample instead of a copy (one per fetch swizzle), with their bindless slots; they go with 'words'.
  struct WordsView {
    u32 swizzle = 0;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = UINT32_MAX;
  };
  std::vector<WordsView> words_views;
  // Port 1547: in 255ths, with alpha_known (above). alpha_scans: how often they were read.
  uint8_t alpha_lo = 0, alpha_hi = 255;
  uint8_t alpha_scans = 0;

  ~HostTexture();  // (port 1439: one copy, in textures.cpp; it was written out wherever one goes)
};
#if defined(__aarch64__)
static_assert(offsetof(HostTexture, slot) + 4 == 64 && offsetof(HostTexture, words) + 8 == 128 && offsetof(HostTexture, handed_from) == 128 &&
                  offsetof(HostTexture, depth_resolved_clean) < 192 && offsetof(HostTexture, last_source_generation) == 192 &&
                  offsetof(HostTexture, exchange_frame) + 8 <= 256,
              "HostTexture: lines 0 and 1 what it is and its image's shape, 2 and 3 where its last resolve is");
#endif

struct TextureBinding {
  uint32_t slot = 0;
  TextureDimension dimension = TextureDimension::Tex2D;
  bool stacked = false;  // a 2D array fetched as 3D (dimension Tex3D)
  RenderScale scale;     // HostTexture::scale
  // The scale its host levels reach (HostTexture::extra_levels), 1x without
  // them; the sampler takes it (SamplerSlotLocked).
  RenderScale lod_scale;
  bool hw_srgb = false;  // asura-nx (asura_renut_hw_srgb): the slot is an sRGB view; never true with the key off
  // Port 569: the bound view's own host format (an integer number format's range, render/texture_int_rule.h); UNKNOWN for
  // a raw-words view, a depth hand-over and the null texture, which read no integer range.
  plume::RenderFormat host_format = plume::RenderFormat::UNKNOWN;
  int8_t exp_offset = 0;  // port 939 (mua2-nx, mua2_fixed16_snorm): HostTexture::mua2_exp_offset of the bound texture
  // Port 1078: the slot holds the one level the fetch reads as its level 0 (the sampler's mip range is level 0 then).
  bool level_view = false;
};

// Flags on a stacked texture's 3D descriptor index (RENUT_STACKED_TEXTURE,
// RENUT_STACKED_LAYER_LINEAR and RENUT_STACKED_LAYER_WRAP in
// shader_common.h). The layer wraps when the fetch constant's Z address mode
// does: the host sampler's W mode does not reach an array index.
constexpr uint32_t kStackedTextureBit = 0x80000000u;
constexpr uint32_t kStackedLayerLinearBit = 0x40000000u;
constexpr uint32_t kStackedLayerWrapBit = 0x20000000u;
// Any descriptor index: bits 26-28 hold HostTexture::scale's code, whose
// factor the shaders divide the texture's size by for texel offsets and
// texel coordinates (RENUT_RESOLUTION_SCALE_SHIFT in shader_common.h).
constexpr uint32_t kResolutionScaleShift = 26;
// The most host levels a resolve destination gets (ExtraLevels).
constexpr uint32_t kMaxExtraLevels = 3;

// Starts a new frame for content checks.
void AdvanceTextureFrameLocked();
// banjo-nx (banjo_renut_diag_draw_log_s): the frame number AdvanceTextureFrameLocked counts.
// banjo-nx (2026-10-19, render-thread proposal 22): inline (called per fetch slot).
inline uint64_t TextureFrameLocked() { return g_texture_frame; }

// D3D::UnlockResource: the CPU has written the resource at 'resource_va'. Any
// thread; does not need State().mutex.
// Port 459: lock_range false: not a texture or surface (no lock range to end; the 64-entry scan left out).
void NoteTextureUnlocked(u32 resource_va, bool lock_range = true);

// Port 1095 (renut_unlock_recheck): before a draw, the textures unlocked since the last one that were already checked in
// this frame are checked again. One load and a compare while nothing was unlocked. Render thread, State().mutex held.
struct alignas(64) UnlockNotes {
  std::atomic<uint32_t> notes{0};  // any thread: a texture's unlock noted (none with the key off)
  uint32_t seen = 0;               // render thread
};
extern UnlockNotes g_unlock_notes;
void RecheckUnlockedTexturesLocked();
inline void RecheckUnlockedLocked() {
  const uint32_t now = g_unlock_notes.notes.load(std::memory_order_acquire);
  if (now != g_unlock_notes.seen) [[unlikely]] {
    g_unlock_notes.seen = now;
    RecheckUnlockedTexturesLocked();
  }
}

// Port 407 (Fable 2 NX's of 2026-11-14; renut_lock_whole_hash): a texture or surface lock's guest range, by serial. A
// tiled texture whose guest extent a lock overlapped since its last check is hashed whole (ContentHash) instead of by
// SampleHash's ends and probes, which missed a video decoder's new frames (most of the bright frames' texels are the
// same white): the older frame was drawn again. Any thread. The unlock notes the same range again, so a check that
// ran between the lock and the end of the writes is followed by a whole hash of the finished data.
// Port 1078: read_only, a lock to read (only the resolved levels' textures tell them apart).
void NoteTextureLockRange(u32 resource, u32 guest_address, u32 size, bool read_only = false);
void NoteTextureUnlockRange(u32 resource);

// Reads the guest data of uploads recorded with a deferred read (linear
// textures) into their staging memory. Before the command list is submitted.
// (Port 1628, third part (host code round, 2026-12-27): asked at every kick and once more at each submission, about ten times a frame,
// and nearly always for nothing: a flag beside what the draws read, not a call and a list on a line of its own.)
void FlushTextureFillsNowLocked();
[[gnu::always_inline]] inline void FlushTextureFillsLocked() {
  if (g_pass_state.texture_fills) [[unlikely]]
    FlushTextureFillsNowLocked();
}

// Bindless slot for the texture bound as 'texture_va'. Falls back to the null
// texture of the fetch constant's dimension when there is nothing to bind.
// banjo-nx (2026-10-19, CPU proposal 2): what a bind did besides its result, for FillTextures' memo to do again on a
// hit: the textures it moved to SHADER_READ and its counters.
struct BindEffects {
  HostTexture *transition[2] = {nullptr, nullptr};
  // banjo-nx (2026-10-19, banjo_deko3d_depth_handover): the target image a destination was sampled through.
  HostSurface *handover_surface = nullptr;
  DepthImage *handover_image = nullptr;
  bool float_sampled = false;  // CountDepthFloatSampled
  bool words_viewed = false;   // CountDepthWords(true)
  // banjo-nx (2026-10-19, render-thread proposal 3): the bind went through a depth resolve's words (a view of them, or
  // a copy; EnsureDepthWordsLocked), which every depth resolve can change: such a memo entry also holds g_depth_epoch.
  bool depth_source = false;
  // banjo-nx (2026-10-27, render thread night): transition[0] is the fetch's own texture (TextureSlot), not a resolve's
  // alias or depth words: the one the frame's content check is for (RefreshBindingLocked).
  bool slot_texture = false;
};
// banjo-nx (2026-10-27, render thread night): BindTextureLocked's work for a binding a memo kept from an earlier frame of
// the same texture epoch, with the same header and fetch words: its texture used this frame and, filled from guest
// memory, the frame's content check (an upload if it changed). False for bindings it does not cover (the caller binds).
bool RefreshBindingLocked(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx);
// Port 1613 (host code round 2, 2026-12-27): what RefreshBindingLocked does for a binding, as far as its header's and fetch's words
// and 'fx' decide it (so the same as long as they are): kAlias, its texture marked used and no more (a resolve's
// destination); kCards, a tiled texture, no volume, whose bytes stand while its cards do; kWhole, anything else: the call. And the
// CPU locks' serial (HostTexture::lock_seen is its low word). render/draw.cpp FillTextures answers the first two in line.
enum class RefreshKind : uint8_t { kUnknown, kWhole, kAlias, kCards };
RefreshKind RefreshKindOf(u32 texture_va, const TextureFetch &device_fetch, const BindEffects &fx);
uint32_t TextureLockSerial();
bool TextureRefreshPlain();  // no switch that makes RefreshBindingLocked do more for a kCards texture is on
// banjo-nx (2026-10-27, render thread night, A/B 35): what g_texture_epoch counts, by the fetch's base page and by the
// header's address (hashed into 4,096 buckets each): a texture made or retired, a resolve destination or depth words
// entry of a page, a depth hand-over's state. A memo entry of a binding that went through no depth words and no
// hand-over is valid while its page's and address's counts are (TextureBindingEpoch), not only while nothing changed
// anywhere: a hand-over or a new resolve destination each frame made every binding of the next frame bind again.
constexpr u32 kTextureEpochBuckets = 4096;
extern uint32_t g_texture_page_epochs[kTextureEpochBuckets];
extern uint32_t g_texture_va_epochs[kTextureEpochBuckets];
inline u32 TextureEpochBucket(u32 key) { return (key * 0x9E3779B1u) >> 20; }
// banjo-nx (2026-10-27, Phase A: texture objects): raised with every bucket either count raises, so an answer whose
// epoch was checked at this generation still holds without reading the buckets (render/draw.cpp TextureObject).
inline constexpr uint64_t &g_texture_bind_gen = g_pass_state.texture_bind_gen;
// Port 1613 (host code round 2, 2026-12-27): the buckets raised in this texture frame and the one before, as a set of bits.
extern TextureEpochFilter g_texture_epoch_filter;
// pgr4-nx (2026-12-08, renut_steady_census): how the last RefreshBindingLocked answered (render/draw.cpp's census):
// 0 at once (a resolve's alias, GPU-written, checked this frame) or not at all, 1 linear (RefreshLinearLocked),
// 2 tiled with clean cards, 3 tiled hashed and the same, 4 tiled hashed and uploaded.
extern u32 g_refresh_kind;
inline void BumpTexturePage(u32 page) {
  ++g_texture_page_epochs[TextureEpochBucket(page)];
  g_texture_epoch_filter.Raise(TextureEpochBucket(page));
  ++g_texture_bind_gen;
}
inline void BumpTextureVa(u32 va) {
  ++g_texture_va_epochs[TextureEpochBucket(va)];
  g_texture_epoch_filter.Raise(TextureEpochBucket(va));
  ++g_texture_bind_gen;
}
// (Port 1613: both of one texture, one function called: it stood in line at a dozen places of the hand-overs and resolves, 200
// bytes with the filter.)
void BumpTextureBindings(u32 page, u32 va);
inline void BumpTextureBindings(const HostTexture &t) { BumpTextureBindings(t.base_page, t.guest_va); }
inline uint64_t TextureBindingEpoch(u32 page, u32 va) {
  return uint64_t(g_texture_page_epochs[TextureEpochBucket(page)]) << 32 | g_texture_va_epochs[TextureEpochBucket(va)];
}
// Bumped by everything BindTextureLocked reads besides its arguments and the guest header: a texture created, retired
// or uploaded, a resolve destination set (every resolve), depth words copied or a view of them made.
// banjo-nx (2026-10-26, the record-time draw path's round 4): raised by every layout change TransitionTextureLocked,
// TransitionSurfaceLocked and TransitionDepthImageLocked make (render/textures.cpp, render/surfaces.cpp): while it, the
// texture frame and epochs and the surface epoch stay the same, a bound texture's or target's layout is the one it was.
// banjo-nx (2026-10-19, render-thread proposal 3): bumped by every depth resolve (GetDepthResolveTextureLocked).
// g_texture_epoch is now bumped only by what changes a binding: a texture made or retired, a view or slot made, a
// resolve destination or depth words entry that changes, depth words copied, a depth hand-over's state; no longer by
// texture uploads (content) or by resolves into the destination already there.
TextureBinding BindTextureLocked(u32 texture_va, const TextureFetch &device_fetch, BindEffects *fx = nullptr);

// Port 569 (render/texture_int_rule.h): a host format's number kind (UNORM / SNORM views of 8-, 16- and 4-bit components;
// Other for the rest), and the stored components (bits 0-3) its view reads data in: all four for a one-component format
// and, with renut_two_component_swizzle, a two-component one (SwizzleMapping repeats their last), else its own.
TextureIntHost TextureIntHostOf(plume::RenderFormat format);
uint32_t TextureDataSources(plume::RenderFormat format);

// banjo-nx (2026-10-19, banjo_deko3d_depth_handover; render/draw.cpp): the slot a depth resolve destination is sampled
// through while its content is a target's image ('mapping': the fetch swizzle as its own views take it), or UINT32_MAX
// (its own texture); and a destination that goes stops holding anything.
uint32_t DepthHandOverSlotLocked(HostTexture &dest, const plume::RenderComponentMapping &mapping, BindEffects *fx);
void DepthHandOverForgetLocked(HostTexture &dest);
// ssasr-nx (2026-12-01, ssasr_cascade_layers; render/draw.cpp): the slot a bind of 'dest' samples when its slices are
// in the cascades' array (else UINT32_MAX), and a texture or target going.
uint32_t CascadeLayersSlotLocked(HostTexture &dest, const plume::RenderComponentMapping &mapping, BindEffects *fx);
void CascadeLayersForgetTextureLocked(const HostTexture &dest);

// The guest memory a texture's data spans: pages[0]/sizes[0] its base level,
// pages[1]/sizes[1] its mip chain (a page is 4 KiB of physical memory; a zero
// page or size is absent).
void TextureGuestExtent(const TextureFetch &fetch, uint32_t pages[2], uint32_t sizes[2]);
// banjo-nx (2026-10-23, render-thread round): the memo line TextureGuestExtent will read for this fetch constant.
void PrefetchTextureGuestExtent(const TextureFetch &fetch);

// Host texture for a resolve into the guest texture, created as a color
// target in 'format' when there is none yet (or the existing one does not
// match, or is of another 'scale': the source target's). Marks it
// GPU-written. 'header_format', when given, is the header's fetch constant as
// it was when the resolve was recorded (the header may be a temporary the
// game has since overwritten).
// blur-nx (2026-11-10, port 76; its key 212: blur_renut_resolve_keep_dest): 'cover_pixels', when not 0, is how many
// pixels a single-sampled resolve writes: one that covers less than an existing destination of another format keeps it
// (the caller then writes its part with a converting draw: dest->host_format != format).
HostTexture *GetResolveTextureLocked(u32 texture_va, plume::RenderFormat format, RenderScale scale,
                                     const d3d::TextureFetchConstant *header_format = nullptr,
                                     uint32_t cover_pixels = 0);

// Port 1078 (kanelynch-nx and spongebob-nx, from Transformers3DOTM-NX; renut_resolve_level_textures): the one-level texture a colour
// resolve into level 'level' (1 or above) of a 2D texture writes as its level 0, made when there is none that fits; a fetch of
// that level alone reads it (BindTextureLocked). Null when it gets none: the key off, not a plain 2D texture, no room, or a
// 'plain' resolve (one sample a texel, no exponent bias) that port 628 writes into a destination with the guest's levels.
HostTexture *GetResolveLevelTextureLocked(u32 texture_va, u32 level, plume::RenderFormat format, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format, bool plain);

// The same for a depth resolve: a kDepthResolveFormat target plus the guest
// words (kDepthResolveWordsFormat), which a texture of a 32-bit 8_8_8_8
// format over the same memory is given (N&B's depth of field reads the depth
// through such a header). Bumps 'resolves'.
// Port 1624 (host code round, 2026-12-27): the destinations the last resolves found by the same address, header words, format and
// scale, a line each: where a resolve went last frame it goes this frame, and finding it took the texture's memo, its table's node, the
// page's entry (two for a depth one) and the texture's own description again. 'epoch': g_texture_table_epoch when it was found (one more
// whenever a scale gets another ratio: render/surfaces.cpp); 0 once the texture has left its address or its page's entry is another's
// (render/textures.cpp ResolvePageChangedLocked). So an entry of now names the texture ResolveTarget would find, and that one is the
// page's.
struct alignas(64) KeptResolveDest {
  u32 va = 0, kind = 0;
  uint64_t header[3] = {};  // the header's fetch words as they lie
  HostTexture *dest = nullptr;
  uint64_t epoch = 0;
};
constexpr uint32_t kKeptResolveDestBits = 5;
extern KeptResolveDest g_kept_resolve_dests[1u << kKeptResolveDestBits];
extern u32 g_kept_resolve_dest_pages[1u << kKeptResolveDestBits];  // their base addresses' pages
inline constexpr uint64_t &g_texture_table_epoch = g_pass_state.texture_table_epoch;
constexpr u32 ResolveDestKind(plume::RenderFormat format, RenderScale scale, bool depth) {
  return u32(format) << 8 | u32(scale.code) << 1 | u32(depth) | 0x80u;  // (never 0: an empty entry's)
}
[[gnu::always_inline]] inline KeptResolveDest &KeptResolveDestAt(u32 va, u32 kind) {
  return g_kept_resolve_dests[(((va >> 2) ^ kind) * 0x9E3779B1u) >> (32 - kKeptResolveDestBits)];
}
// The destination of a resolve into 'va' (GetResolveTextureLocked, GetDepthResolveTextureLocked), if it is kept; nothing is noted for it.
[[gnu::always_inline]] inline HostTexture *KeptResolveDestLocked(u32 va, u32 kind, const void *header) {
  const KeptResolveDest &e = KeptResolveDestAt(va, kind);
  uint64_t words[3];
  std::memcpy(words, header, sizeof(words));
  const uint64_t differ = (e.header[0] ^ words[0]) | (e.header[1] ^ words[1]) | (e.header[2] ^ words[2]) |
                          (e.epoch ^ g_texture_table_epoch) | (uint64_t(e.va ^ va) << 32 | (e.kind ^ kind));
  return differ ? nullptr : e.dest;
}
// What finding it notes for each resolve (ResolveTarget).
void BeginResolveRestLocked(HostTexture &dest, uint64_t was);  // port 2024
[[gnu::always_inline]] inline void NoteResolveDestLocked(HostTexture &dest) {
  const uint64_t now = TextureFrameLocked(), was = dest.checked_frame;
  dest.gpu_written = true;
  dest.uploaded = true;
  dest.used_frame = now;
  dest.checked_frame = now;  // port 2024: the frame of its last resolve (its content is not checked against the memory's)
  if (RestMayBegin(now, was)) [[unlikely]]
    BeginResolveRestLocked(dest, was);
}
HostTexture *GetDepthResolveTextureLocked(u32 texture_va, RenderScale scale,
                                          const d3d::TextureFetchConstant *header_format = nullptr);
// ssasr-nx (2026-11-25): a 2D depth resolve target the size of a stacked depth destination, for a resolve into one of
// its slices other than 0 (drawn there, then copied into the slice).
HostTexture *GetDepthSliceScratchLocked(const HostTexture &like);

// Existing host texture for a guest texture VA, or nullptr.
HostTexture *FindHostTextureLocked(u32 texture_va);
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-10-20): the game's Unlock of 'resource_va', in order with the draws
// (queued by NFSMW's layer): its texture (and stacked copy) checked again at its next use. Render thread.
void MarkTextureUnlockedLocked(u32 resource_va);
#endif
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): a front buffer's texture, the resolve that wrote its memory through another header first.
HostTexture *FindPresentTextureLocked(u32 texture_va);
#endif
// Port 1252 (renut_present_resolved_alias): the header address whose texture Swap shows for 'texture_va' ('format': its fetch
// constant when the game called Swap): the last resolve's into the same memory when that went through another header.
bool PresentResolvedAliasOn();
u32 PresentTextureVaLocked(u32 texture_va, const d3d::TextureFetchConstant &format);
// Port 618 (f3-nx, f3_resolve_lock_readback, off): the header addresses of textures a resolve has written, for the game
// thread's lock check without the renderer's lock (d3d/hooks/resource.cpp: a lock of one reads its texels back first).
// Lock-free; nothing is noted while the key is off.
bool ResolveLockReadbackOn();
void NoteResolvedTextureVa(u32 texture_va);
bool MaybeResolvedTextureVa(u32 texture_va);
void ForgetResolvedTextureVa(u32 texture_va);
// Port 2023: the same by the first page of its memory, for a lock through another header.
bool ResolveLockByMemoryOn();
bool MaybeResolvedMemory(u32 base_page);
void ForgetResolvedMemory(u32 base_page);
// vivapinata-nx (2026-11-11): 't''s texels as stored (no swizzle, no red-blue swap), or kInvalidDescriptor.
uint32_t RawViewSlotLocked(HostTexture &t);

// Port 1078: levels false: the textures of its resolved levels stay (an eviction of the idle texture alone).
void ReleaseHostTextureLocked(u32 texture_va, bool levels = true);
// tekken6-nx (2026-11-25, Azazel's crystal body): the bindless cube slot of the 2D texture a texture index word names (its
// image copied to all six faces of a host cube, made at the first call and copied again when the 2D content changes),
// for a fetch slot a shader samples as a cube (FillTextures). kNullTextureCubeSlot when the word names no 2D texture.
uint32_t CubeTwinSlotLocked(uint32_t index_word, const TextureFetch &fetch);
// Port 506 (dmc_upload_ring_reclaim): UploadRing::AddChunk's callback when a chunk could not be made (render/textures.cpp).
void ReclaimUploadMemoryLocked();

// The game freed the guest memory at physical address 'physical' ('size'
// bytes): the host textures whose data was there go. N&B's level textures are
// headers it sets up itself (XGSetTextureHeader, sub_822E8660 and the
// streaming's sub_822DAB48) over data in its section pools; D3D never destroys
// them, and the game drops them by destroying the pool at a section change
// (game/level_pools.cpp).
// blur-nx (2026-11-17, the Renut audit's #4 and #5): why resolve destinations are made, and the texture pool; the
// 10 s line (banjo_renut_tuning.cpp), atomics only.
std::string ResolveRemakeReport();
void ReleaseHostTexturesInMemoryLocked(u32 physical, u32 size);

// pgr4-nx (2026-12-09, the inlining pass): the already-there test inline, the transition out of line.
void TransitionTextureSlowLocked(HostTexture *texture, plume::RenderTextureLayout layout);
[[gnu::always_inline]] inline void TransitionTextureLocked(HostTexture *texture, plume::RenderTextureLayout layout) {
  if (texture && texture->texture && texture->layout != layout)
    TransitionTextureSlowLocked(texture, layout);
}
// banjo-nx (2026-10-19): a layout a texture is only read in (banjo_deko3d_barrier_lean).
// Port 1434 (host code round, 2026-12-27): the kinds of layouts as sets of bits, in line: one shift and test each, where two
// functions were called two or three times a transition.
template <typename... L>
constexpr uint32_t LayoutSet(L... layouts) {
  return ((1u << uint32_t(layouts)) | ...);
}
constexpr bool LayoutIn(uint32_t set, plume::RenderTextureLayout layout) { return (set >> uint32_t(layout)) & 1u; }
inline constexpr uint32_t kReadOnlyLayouts =
    LayoutSet(plume::RenderTextureLayout::SHADER_READ, plume::RenderTextureLayout::DEPTH_READ,
              plume::RenderTextureLayout::COPY_SOURCE, plume::RenderTextureLayout::RESOLVE_SOURCE);
inline constexpr uint32_t kWriteLayouts =
    LayoutSet(plume::RenderTextureLayout::COLOR_WRITE, plume::RenderTextureLayout::DEPTH_WRITE,
              plume::RenderTextureLayout::COPY_DEST, plume::RenderTextureLayout::RESOLVE_DEST,
              plume::RenderTextureLayout::GENERAL);
constexpr bool ReadOnlyLayout(plume::RenderTextureLayout layout) { return LayoutIn(kReadOnlyLayouts, layout); }
// Port 161 (banjo_deko3d_vertex_texture_barrier): every layout move notes a GPU write; a draw whose vertex shader
// samples textures calls the barrier first.
extern uint64_t g_gpu_writes_since_vertex_barrier;
inline void NoteGpuWriteLayoutLocked(plume::RenderTextureLayout layout) {
  g_gpu_writes_since_vertex_barrier += LayoutIn(kWriteLayouts, layout);
}
void VertexTextureBarrierLocked();
// Port 1434: 'texture' goes from layout 'current' to 'layout': its barrier (none from one read layout to another on deko3d,
// banjo_deko3d_barrier_lean) and 'current' set (not without a command list). 'copies_to', 'copies_from': the layouts whose
// move is one of the copy stage (sasrt_deko3d_copy_wait). 'idle_before_depth_write': port 587's wait after a read.
inline constexpr uint32_t kCopyLayouts =
    LayoutSet(plume::RenderTextureLayout::COPY_SOURCE, plume::RenderTextureLayout::COPY_DEST,
              plume::RenderTextureLayout::RESOLVE_SOURCE, plume::RenderTextureLayout::RESOLVE_DEST);
void MoveLayoutLocked(plume::RenderTexture *texture, plume::RenderTextureLayout &current, plume::RenderTextureLayout layout,
                      uint32_t copies_to, uint32_t copies_from, bool idle_before_depth_write);

// Rebuilds the host levels of a resolve destination (HostTexture::extra_levels)
// over 'rect' of level 0, in host texels, after a resolve wrote it. Leaves the
// texture in SHADER_READ and the command list's framebuffer, pipeline and
// viewport changed.
void UpdateResolveMipsLocked(HostTexture *texture, const plume::RenderRect &rect);
// banjo-nx (2026-10-28, banjo_renut_lazy_resolve_mips; from sa2-nx; render/draw.cpp): makes a resolve destination's
// pending host levels (before a read of them or another write of its level 0; outside a draw's framebuffer).
void FlushResolveMipsLocked(HostTexture &t);

// A single-level color target of a resolve destination's format and host
// size, which a multisampled resolve into one with host levels goes through
// (plume's Vulkan resolve writes every level of its destination, from levels
// the source does not have). Its texture and layout only; kept for reuse.
HostTexture *ResolveStagingLocked(const HostTexture *dest);
// blur-nx (2026-11-10, port 76; its key 219: blur_renut_resolve_exp_bias): a single-sampled target of this format and
// host size (a scratch target) to resolve a whole multisampled target into, and its bindless slot, to draw from it.
HostTexture *ResolveSourceStagingLocked(plume::RenderFormat format, uint32_t width, uint32_t height);
uint32_t ResolveSourceStagingSlotLocked(plume::RenderFormat format, uint32_t width, uint32_t height);

// Bindless sampler slot matching the device fetch constant's sampler state.
// 'lod_scale' (TextureBinding::lod_scale): a texture with host levels, which
// are sampled to LOD log2(lod_scale) with linear blending between them.
uint32_t SamplerSlotLocked(const TextureFetch &device_fetch, RenderScale lod_scale = {});
// Port 482 (sd_renut_scale_ratio_keys, on): the sampler and viewport caches keyed on a scale code's ratio too.
bool LatchScaleRatioKeys();
inline bool ScaleRatioKeysOn() {  // (in line: port 1628; asked for each viewport and each texture's levels)
  const int8_t on = g_pass_state.scale_ratio_keys.load(std::memory_order_relaxed);
  return on ? on > 0 : LatchScaleRatioKeys();
}

// For the memory report: host textures, and of them the resolve destinations
// (which the render resolution scales), with the video memory their levels
// take (estimated from the host format, without the driver's padding).
struct TextureMemory {
  size_t textures = 0;
  uint64_t bytes = 0;
  size_t resolve_targets = 0;
  uint64_t resolve_bytes = 0;
};
TextureMemory TextureMemoryLocked();

} // namespace renut::gpu
