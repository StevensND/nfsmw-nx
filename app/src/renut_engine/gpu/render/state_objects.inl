// Port 1801 (the direct mode made faster, 2026-12-27; renut_state_objects; idea 8000): state objects. Part of render/draw.cpp.
//
// A draw with another shader, blend, depth test or viewport than the draw before it asked FastDrawLocked for all of its answers again:
// two shaders' and a declaration's records, the depth-only answer, the texture mask, the bools and the alpha test, the viewport, the
// render state's number, the spec answers, the pipeline: about 1,500 instructions on 160 lines of code, which in the direct mode
// (renut_direct) come in cold behind the game's own. The scene's states come back every frame. Here each is an object: the answers
// FastDrawLocked had at such a draw, kept under the exact words they were made from (render/state_object.h). A draw behind a kept one
// whose words name an object puts the object's answers where the draw before's stand ("as if a draw of this state had just been drawn",
// RestateLocked), and is then a steady draw (SteadyDrawLocked) with its own textures, geometry and constants.
//
// What no name holds is asked as before: the targets' words, headers and hand-overs, the epochs, the depth restore, the alpha test's
// constant, the texture words the spec answers read, the blend constant, the depth bias, the sample mask, the loop constants. When any
// of it says no, FastDrawLocked goes on from the state put in place, which is the draw's own, and the object is made again from what it
// found. The states with something special (an export, a hook, a point sprite, a cube twin, a pipeline still being built, a declaration
// inside the device or of the game's own) are never made objects. (A clip plane and a 3D fetch were among them until port 1930.)
// banjo_renut_fast_draw_verify: the answers are put in place, then FastDrawLocked works them all out, and the two are compared.
//
// Second part (2026-12-27): the first form found nothing on the console. A scene in tiles was refused whole, for the rect a draw in one tile is
// cut to, and so was every draw that goes with a copy of the whole device (Begin*Vertices: 40 of the hub's 73 such draws a frame), whose
// fields are all marked, the predication among them, the one field no name held. The rect is in the name now (TargetsWord), so every field
// is one that is compared, named or read where it is used, whatever is marked. And the 10 s line says which test sent a draw away.
//
// Port 1892 (2026-12-28; renut_state_passes, A/B 1296): the first draw behind a pass. Tiles set or taken back, a clear, a resolve, a composite, a new
// list or other targets sent the next draw to FastDrawLocked: in the hub 7 of a frame's 100 draws, each ~50 us with what it calls (its 35 KB
// of code come in cold each time), as much as all of the others together. What such a pass moves is little and known: what is bound, the
// targets, the epochs. The draw now makes that good itself (RestateTargetsLocked before its name is asked for, RestateBehindPassLocked behind its
// geometry: FastDrawLocked's steps, in its order) and goes on as every other draw of its state. A composite's draws are objects too (its hook
// runs behind them as before). When any of it says no, FastDrawLocked starts from targets it takes for others (FastState::surface_epoch 0), so it
// asks for everything that follows from them, whatever was put in place.
struct alignas(64) StateObject {
  state_object::StateName name;
  // (160: in the name's third line) the object of the draw that came behind this one last; the spec answers, and their number then; the
  // pipeline's entry.
  StateObject *next = nullptr;
  SpecKeep *keep = nullptr;
  uint64_t answers = 0;
  FastPipeline *entry = nullptr;
  // (192)
  ShaderRecord *vs = nullptr, *ps = nullptr;  // (ps: the device's, before the depth-only answer)
  const VertexDeclarationRecord *declaration = nullptr;
  const u32 *shader_strides = nullptr;
  uint64_t vs_groups = 0, ps_groups = 0;
  plume::RenderShader *host_vs = nullptr, *host_ps = nullptr;
  // (256)
  plume::RenderPipeline *pipeline = nullptr;
  uint64_t rs_epoch = 0;
  uint64_t viewport_made = 0;
  uint64_t chunks[2] = {};
  u32 misc = 0, texture_mask = 0, alpha_func = 7;
  float alpha_threshold = 0.0f;
  u8 base = 0;
  bool depth_writes = false, depth_restore = false, declaration_from_va = false, depth_only = false, depth_readonly = false, blend_used = false;
  // (hooked: port 1892, FastState::hooked; effect: port 1896; fetch: tt_steady_fetch, FastState::steady_fetch)
  bool vs_texture_fetch : 1 = false, hooked : 1 = false, effect : 1 = false, fetch : 1 = false;
  // (320) the entry's draw-time fields, and StateHead::pipelines_made when it was last seen to be the one made for this state: while no
  // entry is made, it is not read
  KeyHot hot;
  u32 pipelines_made = 0;
  u32 fetch_3d = 0;  // port 1930: g_fetch_3d_mask, the slots its shaders sample through tfetch3D
  // (348) read when the viewport is another than the draw before's
  ViewportState viewport;
};
static_assert(offsetof(StateObject, next) == 160 && offsetof(StateObject, vs) == 192 && offsetof(StateObject, pipeline) == 256 &&
              offsetof(StateObject, hot) == 320 && sizeof(StateObject) == 448);
constexpr u32 kStateObjectAsked = 384;  // the lines a draw asks for ahead: all but the viewport's end
[[gnu::always_inline]] inline void AskStateObject(const StateObject *o) {
  const char *const p = reinterpret_cast<const char *>(o);
  for (u32 at = 0; at < kStateObjectAsked; at += 64)
    __builtin_prefetch(p + at);
}
// Port 1881 (2026-12-28; renut_state_ask_ahead, A/B 1289): what the object expected leads to: the first lines of its spec answers and the
// line of either shader's record a draw reads. Its own lines were asked for by the draw before (RestateLocked's end), so that they are named
// before the tests in front of the object's name, not one after another behind it. Hints: an address of an object made again may be an old one.
[[gnu::always_inline]] inline void AskStateParts(const StateObject *o) {
  const auto ask = [](const void *of, size_t at) __attribute__((always_inline)) {  // (a number: 'ps' may be null)
    __builtin_prefetch(reinterpret_cast<const void *>(reinterpret_cast<uintptr_t>(of) + at));
  };
  ask(o->keep, 0);
  ask(o->keep, offsetof(SpecKeep, fetches));
  ask(o->keep, offsetof(SpecKeep, quads));
  ask(o->vs, offsetof(ShaderRecord, draw_summary));
  ask(o->ps, offsetof(ShaderRecord, draw_summary));
}

constexpr u32 kStateSetBits = 7;  // 512 objects, 224 KB: a level's frame has ~130 such draws, of fewer states
using StatePlaces = state_object::Places<kStateSetBits>;
struct StateObjectTable {
  StatePlaces places;
  StateObject objects[StatePlaces::kPlaces];
};
enum StateRefused : u32 { kSrSwitches, kSrCall, kSrResting, kSrTargets, kSrSpecial, kSrUnknown, kSrPipeline, kSrSpec, kSrDrawn, kSrCount };
constexpr const char *kStateRefused[kSrCount] = {"switches", "the call's kind", "resting (few were found)", "targets", "something special on", "no object",
                                                 "pipeline", "spec answers", "found not steady"};
enum StateSpecial : u32 {
  kSpNone, kSpState, kSpDepth, kSpQuery, kSpOverlay, kSpPoints, kSpTiles, kSpClip, kSpCube, kSpBlock, kSpSlots, kSpList, kSpTarget, kSpLayout,
  kSpSplit, kSpEpochs, kSpOther, kSpCount
};
constexpr const char *kStateSpecial[kSpCount] = {"", "no kept state or a hook", "a depth restore", "a query", "a frame's or picture's own pass", "points",
                                                 "tiles", "a clip plane", "a cube or 3D texture", "the block's words", "a vertex slot sampled", "the list",
                                                 "the framebuffer", "the layout", "a frame to be split", "other epochs", "other targets"};
enum StateUnmade : u32 { kUmDraw, kUmSwitches, kUmSteady, kUmTargets, kUmEntry, kUmSpec, kUmSpecial, kUmShader, kUmViewport, kUmCount };
constexpr const char *kStateUnmade[kUmCount] = {"not the fast way", "switches", "not a steady state", "targets", "pipeline", "spec answers", "something special on",
                                                "the shader", "a viewport without its number"};
struct StateObjects {
  // What the kept objects were made with besides g_packet_epoch: another of these, and every name is another (StateName::world).
  uint64_t fw = 0, ft = 0;
  int ab = 0;
  StateObjectTable *table = nullptr;
  state_object::StateName want;  // the name StateHead::want is the mark of
  // The 10 s line's (with StateHead::pays' own).
  state_object::Pays::Counts counts;
  u32 made = 0, made_kinds = 0, refused[kSrCount] = {}, special[kSpCount] = {}, unmade[kUmCount] = {};
  StateSpecial said = kSpNone;                    // what StateAskLocked said last
  bool behind_pass = false;                       // port 1892: something else than a draw stands between the kept draw and the one that asks
  u32 passes[kSpCount] = {}, passed = 0;          // ... what did, and the draws drawn from an object in spite of it
  u32 effects = 0, composites = 0;                // ports 1896, 1897: those by an object of an effect's shader; of a composite
  uint64_t first_tail = 0, first_entry = 0;       // the bits of the first draw refused for the switches: the tail word's that moved, the entry's
};
StateObjects g_state_objects;  // (and g_state_head)

// The device's words: a change of any other of these fields' words changes no kept answer (each is read where it is used, or by none).
constexpr state_object::NameAt kStateNameAt = {
    offsetof(d3d::Device, m_ControlPacket),
    offsetof(d3d::Device, m_WindowPacket),
    offsetof(d3d::Device, m_ValuesPacket) + offsetof(d3d::ValuesPacket, ColorMask),
    offsetof(d3d::Device, m_ValuesPacket) + offsetof(d3d::ValuesPacket, StencilRefMaskBF),
    d3d::kDeviceOffsetVtxCntl,
    d3d::kDeviceOffsetVertexShader,
    d3d::kDeviceOffsetPixelShader,
    d3d::kDeviceOffsetVertexDeclaration,
    offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, VertexShaderB)};
static_assert(sizeof(d3d::ControlPacket) == sizeof(state_object::StateName::control) &&
              sizeof(d3d::WindowPacket) == sizeof(state_object::StateName::window) &&
              sizeof(d3d::ValuesPacket) - offsetof(d3d::ValuesPacket, StencilRefMaskBF) == sizeof(state_object::StateName::values) &&
              FieldsOfRange(kStateNameAt.word_29c0, 4) == kField29C0 && FieldsOfRange(kStateNameAt.bools, 32) == kFieldBools);
// The fields whose words are the name's, or are read where they are used (the loop constants, the depth bias, the sample mask).
constexpr u32 kFieldsNamed =
    kFieldBools | kFieldDest | kFieldViewPackets | kFieldMisc | kField29C0 | kFieldDecl | kFieldShaders | kFieldPredication;
// (Every field is one or the other: no draw is refused for what is marked, not even with all of them, as a whole copy's are.)
static_assert((kFieldsNamed & kFieldsSteady) == 0 && (kFieldsNamed | kFieldsSteady) == kFieldsAll);

// What a state's answers read of its targets, by number: the render state's part of them (RenderStateSig), their sizes and scale, which
// there are, their RB_COLOR_INFO (SpecKeepHolds). Never one number for two contents. 0: not to be told (renut_color_info_epoch off).
struct TargetsName {
  u32 words[20];
  bool operator==(const TargetsName &) const = default;
};
// tabletennis-nx (2026-12-29): found by a mark, in sets of four. All 32 of them were compared in turn before, 80 bytes each, and a name that
// had to make room came back with another number, which no object of its states has: four times as many now.
struct TargetsNames {
  static constexpr u32 kSetBits = 5, kWays = 4;
  u32 mark[1u << kSetBits][kWays] = {};
  u32 number[1u << kSetBits][kWays] = {};
  u8 next[1u << kSetBits] = {};
  u32 count = 0;
  TargetsName names[1u << kSetBits][kWays] = {};
};
TargetsNames g_targets_names;
// A record, a host shader or a switch moved: every object is another's from here on.
[[gnu::cold, gnu::noinline]] void StateWorldMoved() {
  g_state_head.epoch_seen = g_state_head.packet_epoch;
  StateNamesMove();
}
[[gnu::noinline]] u32 TargetsNameLocked(FastState &f) {
  if (!f.rs_sig_valid)
    return 0;
  const Targets &t = f.targets;
  TargetsName n{};
  std::memcpy(n.words, f.rs_sig, sizeof(f.rs_sig));
  n.words[8] = t.width;
  n.words[9] = t.height;
  n.words[10] = t.guest_width;
  n.words[11] = t.guest_height;
  n.words[12] = u32(t.scale.code);
  n.words[13] = std::bit_cast<u32>(t.scale.Factor());
  n.words[14] = t.color_count | u32(t.depth != nullptr) << 8 | u32(t.depth_dropped) << 9 | u32(t.depth_kept_smaller) << 10 |
                u32(t.depth_larger) << 11;
  for (u32 i = 0; i < std::min<u32>(t.color_count, 4u); ++i)
    n.words[15 + i] = t.colors[i] ? t.colors[i]->color_info_word : 0u;
  static_assert(sizeof(n) == 80);
  u32 mark = draw_hash::kSeed;
  for (u32 i = 0; i < 20; i += 2)
    mark = draw_hash::Step(mark, n.words[i] | uint64_t(n.words[i + 1]) << 32);
  TargetsNames &k = g_targets_names;
  const u32 set = draw_hash::Slot(mark, TargetsNames::kSetBits);
  for (u32 way = 0; way < TargetsNames::kWays; ++way)
    if (k.mark[set][way] == mark && k.number[set][way] && k.names[set][way] == n)
      return f.targets_name = k.number[set][way];
  if (k.count == state_object::kTargetsMost) [[unlikely]] {  // (the numbers begin again, for names of another world)
    k = {};
    StateWorldMoved();
  }
  const u32 way = k.next[set]++ % TargetsNames::kWays;
  k.names[set][way] = n;
  k.mark[set][way] = mark;
  return f.targets_name = k.number[set][way] = ++k.count;
}

[[gnu::cold, gnu::noinline]] void StateObjectsMake() { g_state_objects.table = new StateObjectTable; }
// What stands between the kept answers and a draw and is told by no field: asked once behind a draw of FastDrawLocked's. Whatever turns one
// of them on later ends the kept state (SteadyOffLocked) or is another draw of FastDrawLocked's or DrawStateLocked's own; a switch that
// moves clears the switches' table, which every draw asks. (SteadyMakeLocked asks the same of the state it makes; here the state before is
// only what the next draw's is put over.)
// (Second part: the first one that says no by its name, for the 10 s line. The tiles are only asked whether the kept viewport is of these.)
// Port 1892: with renut_state_passes what a pass moved is noted in 'passed', a bit each, and does not send the draw away: it makes that good.
[[gnu::always_inline]] inline StateSpecial StateSpecialLocked(const FastState &f, uint64_t ew, uint64_t fw, u32 &passed,
                                                                  const u8 *device_state) {
  auto &s = State();
  const bool stays = Ft(f.steady_ft, kFtStatePasses);
  const auto away = [&passed, stays](StateSpecial why) {
    passed |= 1u << why;
    return !stays;
  };
  if (!f.valid) [[unlikely]]
    return kSpState;
  // (f.hooked: a composite or a final copy, port 1605. A hook that ran passes of its own ends the kept state: 'valid'.)
  if (f.hooked && away(kSpState)) [[unlikely]]
    return kSpState;
  if (g_early_depth_listed >= 0) [[unlikely]]
    return kSpDepth;
  if (native::g_occlusion_query_open) [[unlikely]]
    return kSpQuery;
  if (fsr3::g_live || g_uip.active || g_cube_half.target_va ||
      ((ew & kEwStrips) && g_smaa_strips.target && !AnotherStripLocked(device_state))) [[unlikely]]
    return kSpOverlay;
  if (f.steady_primitive == kPointList) [[unlikely]]
    return kSpPoints;
  if (Fw(fw, kFwPredicationFull)) [[unlikely]]
    return kSpTiles;
  if ((f.viewport_tiles != g_tiles.size() || f.viewport_predication != g_replay_predication) && away(kSpTiles)) [[unlikely]]
    return kSpTiles;
  if (g_draw_sc_clip_plane && !StateKindsOn()) [[unlikely]]  // (port 1930)
    return kSpClip;
  if ((g_fetch_3d_mask | g_draw_cube_mask) != 0 && (g_draw_cube_mask != 0 || !StateKindsOn())) [[unlikely]]
    return kSpCube;
  if (g_draw_sc_track.AnyLeft()) [[unlikely]]
    return kSpBlock;
  if ((f.texture_mask >> d3d::kTextureFetchSlots) != 0) [[unlikely]]
    return kSpSlots;
  if ((!s.list_open || g_bound.generation != s.list_generation) && away(kSpList)) [[unlikely]]
    return kSpList;
  if ((!g_bound.framebuffer || g_bound.framebuffer != f.bound_framebuffer) && away(kSpTarget)) [[unlikely]]
    return kSpTarget;
  if ((!g_bound.layout || f.bind_layout_epoch != g_layout_epoch || !g_bound.pushed_ubos || !g_bound.shared_words_set) && away(kSpLayout))
      [[unlikely]]
    return kSpLayout;
  if ((ew & kEwSplit) && (g_split_draws || banjo::renut_gpu::g_ab_off_plain == 1102 ||
                          Video::UploadsLocked().CurrentChunk() >= std::min<size_t>(g_split_chunks, 3))) [[unlikely]]
    return kSpSplit;
  return kSpNone;
}
// Port 1892: whether an epoch has moved since the kept draw, or, for a depth target whose EDRAM may be restored, a target was written.
[[gnu::always_inline]] inline bool StateEpochsMoved(const FastState &f) {
  return banjo::renut_gpu::Line64Differs(reinterpret_cast<const u8 *>(&f), reinterpret_cast<const u8 *>(&g_draw_epochs), true) ||
         (f.steady_depth_restore && (g_surface_write_seq != f.sasrt_write_seq || g_depth_restores_held != 0));
}
[[gnu::noinline]] bool StateAskLocked(FastState &f, uint64_t ew, uint64_t fw, const u8 *device_state) {
  StateObjects &k = g_state_objects;
  f.steady_restate = kRestateNo;
  u32 passed = 0;
  if (const StateSpecial special = StateSpecialLocked(f, ew, fw, passed, device_state); special != kSpNone) [[unlikely]] {
    k.said = special;
    return false;
  }
  if (Ft(f.steady_ft, kFtStatePasses)) {  // port 1892
    if (StateEpochsMoved(f))
      passed |= 1u << kSpEpochs;
    k.behind_pass = passed != 0;
    for (u32 bits = passed; bits; bits &= bits - 1)
      ++k.passes[std::countr_zero(bits)];
  }
  const int ab = AbOfKept();
  if (k.fw != fw || k.ft != f.steady_ft || k.ab != ab) {
    k.fw = fw, k.ft = f.steady_ft, k.ab = ab;
    StateWorldMoved();
  }
  if (f.steady_headers == kSteadyNotMade || Ft(f.steady_ft, kFtStatePasses)) {  // (else SteadyMakeLocked, or the object, set them)
    std::memcpy(f.steady_bound, &g_bound, sizeof(f.steady_bound));
    f.steady_timed = gpu_profile::Timed();
  }
  f.steady_split = false;
  f.steady_restate = kRestateYes;
  return true;
}

// The object's answers put where the draw before's stand. Every field of FastState is either set here, left as the draw before had it
// (what is of the targets, the textures and the chain) or not read (tools/tests/state_object_test.py lists them).
[[gnu::always_inline]] inline void StateObjectTake(FastState &f, StateObject &o, const u8 *device_state, u32 fields, uint64_t ft) {
  if (f.steady_armed && f.steady_armed != f.seq)
    SteadyRunCount();  // (its draws had the answers of before)
  f.steady_armed = f.seq;
  SharedConstants &sc = DrawSharedLocked();
  const d3d::Device &dev = *reinterpret_cast<const d3d::Device *>(device_state);
  // The shaders, the declaration, what follows from them.
  f.vs = o.vs;
  f.ps = o.ps;
  f.steady_ps = o.depth_only ? nullptr : o.ps;
  f.host_vs = o.host_vs;
  f.host_ps = o.host_ps;
  f.declaration = o.declaration;
  f.shader_strides = o.shader_strides;
  f.declaration_from_va = o.declaration_from_va;
  f.depth_only = o.depth_only;
  f.shaders_fast = true;
  f.hooked = o.hooked;
  f.vs_texture_fetch = o.vs_texture_fetch;
  f.steady_fetch = o.fetch;
  f.steady_vs_groups = o.vs_groups;
  f.steady_ps_groups = o.ps_groups;
  f.steady_base = o.base;
  f.draw_texture_mask = f.steady_chunk_mask = o.texture_mask;
  f.steady_chunks[0] = o.chunks[0];
  f.steady_chunks[1] = o.chunks[1];
  f.export_none = f.export_streams_ok = f.export_fetch_ok = f.export_index_ok = f.export_textures_ok = false;
  // The pipeline, its key, the render state's number.
  f.pipeline = o.pipeline;
  f.pipeline_settled = true;
  f.kp = &o.entry->key;
  f.kp_hot = o.hot;
  f.blend_used = o.blend_used;
  f.key_misc = o.misc;
  f.key_rs_epoch = f.rs_epoch = o.rs_epoch;
  f.rs_valid = false;  // (its words: read again by the next draw that asks)
  f.key_spec_kp = nullptr;
  if (f.spec_held_keep != o.keep || f.spec_held_seq != f.seq || f.spec_held_gen != g_spec_gen)
    f.spec_held_keep = nullptr;  // (RestateSettleLocked)
  // What a steady draw keeps with them.
  f.steady_packet_key = g_chain_hint.packet_key;
  f.steady_primitive = u8(o.name.primitive);
  f.steady_headers = kSteadyNotListed;
  f.steady_depth_writes = o.depth_writes;
  f.steady_depth_restore = o.depth_restore;
  f.steady_alpha = !o.depth_only && o.ps && o.alpha_func != 7;  // (asked for this draw; then as its answer says)
  f.steady_extra = f.steady_timed || o.vs_texture_fetch;
  g_handover_depth_readonly = o.depth_readonly;
  // The block's words.
  u32 bools[8];
  for (u32 i = 0; i < 8; ++i) {
    u32 word;
    std::memcpy(&word, o.name.bools + 4 * i, 4);
    bools[i] = __builtin_bswap32(word);
  }
  SetShared(sc, sc.booleans, bools);
  f.bools_read = true;
  if ((fields & kFieldBools) && Ft(ft, kFtLoopConstants))
    SetLoopConstantsOn(sc, dev);
  // Port 1930: the clip plane is no part of the name (its control word is): this draw's own, or zeros behind a draw that had one.
  SetUserClipPlane(sc, dev, o.vs->hash, Ft(ft, kFtClipPlaneSkip));
  g_fetch_3d_mask = o.fetch_3d;
  f.alpha_test_func = o.alpha_func;
  SetShared(sc, sc.alpha_test_func, o.alpha_func);
  SetShared(sc, sc.alpha_threshold, o.alpha_threshold);
  if (f.viewport_made != o.viewport_made) {
    const ViewportState &v = o.viewport;
    f.viewport = v;
    f.viewport_made = o.viewport_made;
    f.vp_serial = 0;
    SetShared(sc, sc.screen_space, u32(v.screen_space ? 1 : 0));
    SetShared(sc, sc.screen_scale, v.screen_scale);
    SetShared(sc, sc.screen_offset, v.screen_offset);
    SetShared(sc, sc.depth_remap, v.depth_remap);
    SetShared(sc, sc.viewport_size, v.guest_size);
    SetShared(sc, sc.pixel_origin, v.pixel_origin);
  }
}

// Whether the kept draw's textures must be filled again for this state (its slots, or their device bytes, are others), and which of
// its slots have the last fill's bytes. A state that samples nothing leaves the block's words, as FastDrawLocked does.
[[gnu::noinline]] bool RestateTexturesLocked(FastState &f, const u8 *device_state, const ChainHint &chain, u32 &same_bytes) {
  const u32 mask = f.draw_texture_mask;
  const bool behind_pass = g_state_objects.behind_pass;  // port 1892
  if (!mask) {
    f.textures_valid = true;
    f.texture_mask = 0;
    KeepTextureBytes(f, 0);
    f.texture_frame = TextureFrameLocked();
    f.texture_epoch = g_texture_epoch;
    f.depth_epoch = g_depth_epoch;
    f.fx_float_sampled = f.fx_words_viewed = 0;
    if (f.bind_layout_epoch == g_layout_epoch || behind_pass) [[likely]]  // (else the targets are to be bound again: the epochs' test)
      f.layout_epoch = g_layout_epoch;
    return false;
  }
  // (Port 1892: behind a pass that moved an epoch of theirs, the slots are asked for again, as by FastDrawLocked.)
  const bool moved = behind_pass && (f.texture_epoch != g_texture_epoch || f.depth_epoch != g_depth_epoch ||
                                     f.texture_frame != TextureFrameLocked() || f.layout_epoch != g_layout_epoch);
  if (!moved && f.textures_valid && f.tex_bytes_valid && f.texture_mask == mask && f.tex_bytes_mask == mask) {
    same_bytes = mask;
    if ((chain.fields & (kFieldFetch | kFieldTexWords)) && steady::ChunksChanged(f.steady_chunks, chain.changed)) {
      same_bytes = SlotsWithBytesSame(f, device_state, mask);
      if (same_bytes != mask)
        return true;
    }
    if (((g_fetch_3d_mask ^ f.tex_3d_mask) & mask) != 0) [[unlikely]]  // port 1930: the same slots and bytes, read as another kind
      return true;  // (SlotsOfAnotherKind: RefillTexturesLocked fills these again)
    // (As RefillTexturesLocked's own test: bound through a depth resolve, a slot is asked for again.)
    for (u32 bits = mask; bits; bits &= bits - 1) {
      const BindEffects &fx = f.fx[std::countr_zero(bits)];
      if (fx.depth_source || fx.handover_surface || fx.handover_image)
        return true;
    }
    return false;
  }
  same_bytes = f.tex_bytes_valid ? SlotsWithBytesSame(f, device_state, mask & f.tex_bytes_mask) : 0u;
  return true;
}
// Behind every test, as SteadyRetextureLocked: the slots filled, the spec answers' words compared with the block's, the block's changed
// lines pushed. false: FastDrawLocked goes on.
// Port 1892: 'behind_pass': the targets are bound behind this, and the block may have to be pushed whole (a new list).
[[gnu::noinline]] bool RestateSettleLocked(FastState &f, SpecKeep &keep, const u8 *device_state, uint64_t fw, u32 same_bytes,
                                           bool refill, bool behind_pass, const SteadyFetch &fetch) {
  SharedConstants &sc = DrawSharedLocked();
  if (refill) {
    RefillTexturesLocked<true>(device_state, sc, f.targets, f.draw_texture_mask, same_bytes, true, fw, false, nullptr, nullptr, 0);
    f.steady_headers = kSteadyNotListed;
    if (!f.steady_seq || (f.bind_layout_epoch != g_layout_epoch && !behind_pass)) [[unlikely]]
      return f.steady_seq && SteadyRebindsOn() ? false : WordsRefused(kWwFill, nullptr, sc);  // (SteadyRebindLocked's)
  }
  if (fetch.call && !SteadyFetchLocked(f, device_state, fetch, fw)) [[unlikely]]
    return WordsRefused(kWwFetch, nullptr, sc);
  const bool held = f.spec_held_keep == &keep;
  const u32 seen = g_spec_lines_seen | (g_sc_dirty & ~g_sc_spec_exempt), lines = held ? seen : ~0u;
  if (keep.dims_epoch != Video::TextureSlotDimsEpochLocked()) [[unlikely]] {  // port 1877: another texture came or went
    if (!SpecSizesStand(keep, sc))
      return WordsRefused(kWwWords, &keep, sc);
    ++g_steady_counts.spec_words;
    g_spec_lines_seen = 0;
  } else if (lines & kSpecLines) {
    if (SpecInputsCompare(keep, sc, lines) != kSpecSame)
      return WordsRefused(kWwWords, &keep, sc);
    ++g_steady_counts.spec_words;
    g_spec_lines_seen = 0;
  } else {
    g_spec_lines_seen = lines;
  }
  g_sc_spec_exempt = 0;
  if (!held) {
    g_spec_cur = &keep;
    ++g_spec_gen;  // (other answers)
    f.spec_held_keep = &keep;
    f.spec_held_seq = f.seq;
    f.spec_held_gen = g_spec_gen;
    f.spec_held_mask = keep.color_mask;
    f.spec_held_ab = keep.ab;
    f.spec_held_per_instance = keep.per_instance;
    f.spec_held_bound = keep.bound_fetches;
  }
  f.key_spec_gen = g_spec_gen;
  f.key_spec_kp = f.kp;
  f.key_spec_keep = &keep;
  f.key_spec_answers = keep.answers_gen;
  if (behind_pass && !g_bound.pushed_shared_valid) [[unlikely]]
    PushSharedConstants(State().command_list, sc);
  else if (g_sc_dirty)
    PushSharedDirty();
  return true;
}
// Port 1892: the targets of a draw behind a pass, as FastDrawLocked finds them: the kept draw's while their words, their headers, the surfaces
// and what left one of them out stand, else gathered again ('others'). false: a case for FastDrawLocked (a resolve still in one of their
// images, a target of the overlay's). Whatever it says, the kept state's targets are this draw's or marked as nobody's (DrawStateLocked).
[[gnu::noinline]] bool RestateTargetsLocked(FastState &f, const u8 *device_state, u32 fields, uint64_t fw, bool &others) {
  const GuestDevice device(device_state);
  auto &s = State();
  if (!device.valid() || !EnsurePushedBuffers() || (!s.list_open && !Video::EnsureCommandListLocked()) || !f.steady_seq)
    return false;
  SyncBound(s);
  const u32 dc = u32(device.dev().m_ControlPacket.DepthControl);
  const Targets &t = f.targets;
  others = !f.target_words_valid || f.surface_epoch != SurfaceEpochLocked() ||
           ((fields & kFieldTargets) &&
            std::memcmp(device_state + d3d::kDeviceOffsetRenderTargets, f.target_words, sizeof(f.target_words)) != 0) ||
           ((fields & kFieldDest) && TargetHeadersMovedLocked(device_state, t)) ||
           ((fields & kFieldViewPackets) &&
            (t.depth_dropped || t.depth_kept_smaller || t.depth_larger ||
             (Fw(fw, kFwDropUnusedDepth) && t.depth && t.color_count && (dc & 3u) == 0u)));
  if (others) {
    Targets now;
    if (!GatherTargets(device, now))
      return false;
    DropSmallerColours(device, now);
    if (now.depth && now.color_count && now.depth->scale != now.scale) {
      if (UiRedirectedLocked())  // (it may take the overlay's depth target)
        return false;
      const u32 ps_va = device.U32(d3d::kDeviceOffsetPixelShader), vs_va = device.U32(d3d::kDeviceOffsetVertexShader);
      const ShaderRecord *const vs = FindShaderLocked(vs_va, RecordKind::VertexShader), *const ps = FindShaderLocked(ps_va, RecordKind::PixelShader);
      DropSmallerDepth(device, now, vs ? vs->hash : 0, ps ? ps->hash : 0);
    }
    if (Fw(fw, kFwDropUnusedDepth) && now.depth && now.color_count && (dc & 3u) == 0u) {
      now.depth = nullptr;
      now.depth_dropped = true;
    }
    UseTargets(now);
    f.targets = now;
    f.targets_name = 0;  // port 1801
    f.surface_epoch = SurfaceEpochLocked();
    std::memcpy(f.target_words, device_state + d3d::kDeviceOffsetRenderTargets, sizeof(f.target_words));
    f.target_words_valid = true;
    f.rs_sig_valid = RenderStateSig(now, f.rs_sig);
    f.vp_serial = 0;
    f.profile_label = UINT32_MAX;
    SharedConstants &sc = DrawSharedLocked();
    SetShared(sc, sc.resolution_scale, now.scale.Factor());
    SetShared(sc, sc.pad_1352[1], std::bit_cast<float>(InternalHeightsWord()));
  } else if (t.depth && Fw(fw, kFwDepthRestore) && (g_surface_write_seq != f.sasrt_write_seq || g_depth_restores_held != 0)) {
    DepthRestoreGatherLocked(t.depth, DrawUsesDepth(dc));
  }
  f.sasrt_write_seq = g_surface_write_seq;
  if (g_uip.active || g_cube_half.target_va)  // (the gather began one: as StateSpecialLocked)
    return false;
  // A resolve left in the image of one of them is FastDrawLocked's (HandOverBeforeDrawLocked).
  for (u32 i = 0; i < f.targets.color_count; ++i)
    if (!f.targets.colors[i] || f.targets.colors[i]->handed)
      return false;
  if (f.targets.depth && f.targets.depth->handed)
    return false;
  f.handed_none_gen = g_handed_gen;
  return true;
}
// Behind its geometry: what the pass moved made good, in FastDrawLocked's order: the textures and the block's words, the export buffer, the targets,
// the layout. kStWhyCount: the kept state is the draw's as if nothing had stood between (SteadyDrawLocked asks all of it once more).
[[gnu::noinline]] u32 RestateBehindPassLocked(FastState &f, const Restate &r, const u8 *device_state, uint64_t fw, u32 same_bytes, bool refill,
                                              const SteadyFetch &fetch) {
  auto &s = State();
  // (The geometry may have ended the list or moved a target.)
  if (!s.list_open || g_bound.generation != s.list_generation || !banjo::renut_gpu::record::InlineOps(s.command_list))
    return kStBound;
  if (f.surface_epoch != SurfaceEpochLocked() || f.handed_none_gen != g_handed_gen ||
      (f.steady_depth_restore && (g_surface_write_seq != f.sasrt_write_seq || g_depth_restores_held != 0)))
    return kStTargets;
  plume::RenderCommandList *const cmd = s.command_list;
  if (!RestateSettleLocked(f, *r.keep, device_state, fw, same_bytes, refill, true, fetch))
    return kStWords;
  // (Behind the fill, whose copies and conversions bind buffers of their own; a new list has none.)
  SharedConstants &sc = DrawSharedLocked();
  if (!(g_bound.memexport && sc.memexport_address == g_bound.memexport_address)) {
    if (!DrawMemExportLocked(s, cmd, sc, Fw(fw, kFwMemexportKept)))
      return kStBound;
    if (g_sc_dirty) {
      g_spec_lines_seen |= g_sc_dirty & ~g_sc_spec_exempt;
      g_sc_spec_exempt = 0;
      PushSharedDirty();
    }
  }
  const Targets &t = f.targets;
  const u32 dc = f.kp_hot.depth_control;
  if (r.targets || !g_bound.framebuffer || g_bound.framebuffer != f.bound_framebuffer || f.bind_layout_epoch != g_layout_epoch ||
      f.framebuffer_epoch != FramebufferEpochLocked() ||
      (f.steady_depth_writes && t.depth->layout != plume::RenderTextureLayout::DEPTH_WRITE)) {
    InheritEdramBeforeDrawLocked(t, f.kp_hot.color_mask, f.kp->blend_control);
    if (!BindTargets(t, f.steady_depth_writes, f.kp_hot.color_mask, DrawKeepsDepth(dc) && Fw(fw, kFwHandOverSampled)))
      return kStTargets;
    ZcullClearAtBindLocked(t, dc);  // port 1256
    f.bound_framebuffer = g_bound.framebuffer;
    f.bind_layout_epoch = g_layout_epoch;
    f.framebuffer_epoch = FramebufferEpochLocked();
  }
  // The bind moved the targets' layouts, behind the fill: the slots stand when all they sample is still where the fill had it moved to
  // (FastDrawLocked asks the same of the next draw).
  if (f.layout_epoch != g_layout_epoch) {
    if (f.draw_texture_mask && !f.textures_valid)  // (a slot of no kept answer: 'fx' is not known to be its)
      return kStEpochs;
    if (!SampledLayoutsHold(f))
      return kStEpochs;
    f.layout_epoch = g_layout_epoch;
  }
  f.spec_held_dims = r.keep->dims_epoch;  // (RestateSettleLocked: of now, unless the fill moved it: the epochs' test)
  if (!g_bound.layout)
    BindDrawLayoutLocked(cmd, s, true);
  if (!g_bound.pushed_ubos || !g_bound.shared_words_set)
    BindPushedLocked(cmd);
  std::memcpy(f.steady_bound, &g_bound, sizeof(f.steady_bound));
  return kStWhyCount;
}
// tabletennis-nx (2026-12-29): a draw of the kept state or of its state's object whose own geometry or textures moved what is bound (an image moved for
// sampling, a conversion: the pass it was to be in has ended) was FastDrawLocked's to make good, 3 to 5 of a frame. That is what a pass between two draws
// moves, and it is made good in the same place and order (RestateBehindPassLocked). A steady draw whose vertices begin elsewhere than the kept one's has
// that in one word of the block, as a draw of an object has.
// Off until it has run in the game: the verify does not compare the steady draws it binds again (A/B 100213 measures nothing while it is off).
REXCVAR_DEFINE_BOOL(tt_steady_rebinds, false, "Tabletennis",
                    "Renut's renderer: a draw of a kept state whose own textures or geometry ended the pass binds again what that took away, or gets another "
                    "base vertex, and stays on the short way. The same commands. false: the fast draw's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SteadyRebindsOn() {
  static constinit std::atomic<int8_t> slot{0};
  return ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(tt_steady_rebinds)); }) && banjo::renut_gpu::TtAbOn(100213);
}
// 'filled': the textures are this draw's already. false: refused as before; what is bound is then noted as it is and the targets are asked for anew.
[[gnu::cold, gnu::noinline]] bool SteadyRebindLocked(FastState &f, const Restate *restate, const u8 *device_state, const DrawCall &call, u32 vertex,
                                                     u32 fields, uint64_t fw, uint64_t ft, u32 same_bytes, bool filled, bool refill,
                                                     const SteadyFetch &fetch) {
  const VideoState &s = State();
  auto *const keep = const_cast<SpecKeep *>(static_cast<const SpecKeep *>(f.spec_held_keep));
  if (!Ft(ft, kFtStatePasses) || !f.steady_seq || (!restate && !keep) || !s.list_open || g_bound.generation != s.list_generation ||
      f.steady_bound[0] != g_bound.generation || !g_bound.pushed_shared_valid)
    return false;
  SharedConstants &sc = DrawSharedLocked();
  const bool moved = f.steady_vertex != vertex;
  if (moved) {  // (a restated draw's is set)
    f.steady_vertex = vertex;
    SetBaseVertex(sc, vertex);
    ++g_steady_vertices;
  }
  const bool bound = !SameBytes<sizeof(f.steady_bound)>(f.steady_bound, &g_bound) || f.bind_layout_epoch != g_layout_epoch;
  if (!bound && !moved)
    return false;  // (the words: the pipeline is another)
  if (!restate && refill && !filled) {  // (as SteadyRetextureLocked)
    if (f.seq != f.steady_armed)
      SteadyRunCount();
    if (f.steady_ps && f.alpha_test_func != 7)
      f.steady_alpha = true;
  }
  if (!bound)
    return RestateSettleLocked(f, *keep, device_state, fw, same_bytes, refill && !filled, false, fetch);
  const Restate own{nullptr, 0, false, false, false, false, keep};
  if (RestateBehindPassLocked(f, restate ? *restate : own, device_state, fw, same_bytes, refill && !filled, fetch) != kStWhyCount) {
    f.surface_epoch = 0;  // (as DrawStateLocked behind a pass)
    return false;
  }
  if (!restate)
    RestateBindsLocked(s.command_list, f, device_state, call.primitive, fields, ft);
  ++g_steady_rebinds;
  return true;
}
// A draw behind a kept state that ended for nothing but a pass (SteadyPassedLocked): the kept state is asked for all the same.
[[gnu::noinline]] bool StateTakenUpLocked(FastState &f) {
  f.steady_restate = kRestateAsk;
  if (!f.valid || !steady::Follows(f.seq, g_chain_hint.seq))
    return false;
  f.steady_seq = f.seq;
  return true;
}
// The state's binds, as FastDrawLocked's (the targets are bound: asked).
[[gnu::noinline]] void RestateBindsLocked(plume::RenderCommandList *cmd, FastState &f, const u8 *device_state, u32 primitive, u32 fields,
                                          uint64_t ft) {
  const GuestDevice device(device_state);
  const d3d::Device &dev = device.dev();
  plume::RenderPipeline *const pipeline = f.pipeline;
  if (g_bound.pipeline != pipeline && (cmd != banjo::renut_gpu::record::g_proxy || Ft(ft, kFtPipelineAsks)))
    plume::Deko3DPrefetchPipelineShaders(pipeline);
  if (f.vp_serial != g_bound.viewport_serial || f.vp_count != f.targets.color_count) {
    SetViewport(cmd, f.viewport.viewport, f.viewport.scissor, f.targets.color_count, false, false);
    f.vp_serial = g_bound.viewport_serial;
    f.vp_count = u8(f.targets.color_count);
  }
  if (g_bound.pipeline != pipeline) {
    if (!g_bound.pipeline)
      g_bound.depth_bias_set = false;  // rr6-nx: after an internal pass, whose pipeline set its own bias
    ::renut::gpu::census::Scope pipeline_scope(::renut::gpu::census::kSetPipeline);
    banjo::renut_gpu::record::detail::SetPipeline(pipeline);  // (InlineOps: asked)
    g_bound.pipeline = pipeline;
  }
  if (!(g_bound.depth_bias_set && !(fields & (kFieldDest | kFieldViewPackets | kFieldMisc)) &&
        g_bound.depth_bias_kind == DepthBiasKindOf(primitive)))
    SetDrawDepthBias(cmd, dev, f.targets.scale.Factor(), primitive);
  float blend_constant[4];
  if (f.blend_used && DrawBlendConstant(dev, *f.kp, blend_constant) &&
      !(g_bound.blend_constant_set && SameBytes<sizeof(blend_constant)>(blend_constant, g_bound.blend_constant))) {
    if (SetBlendConstant(cmd, blend_constant)) {
      std::memcpy(g_bound.blend_constant, blend_constant, sizeof(blend_constant));
      g_bound.blend_constant_set = true;
    }
  }
  SetSampleMaskLocked(cmd, device, f.targets, Ft(ft, kFtSampleMask), Ft(ft, kFtSampleMaskKept));
  std::memcpy(f.steady_bound, &g_bound, sizeof(f.steady_bound));
}

[[gnu::always_inline]] inline int StateRefuse(StateRefused why) {
  ++g_state_objects.refused[why];
  return 0;
}
// Which of the tests before the name's sent the draw away (none of them has a side but the last, which has said no already).
[[gnu::noinline]] int StateRefuseFirst(const DrawCall &call, uint64_t ft, uint64_t fw, uint64_t ew) {
  StateObjects &k = g_state_objects;
  const uint64_t tail = ::banjo::renut_gpu::g_draw_switches.w[::banjo::renut_gpu::kDwFastDrawTail];
  if (tail != ft || !fw || (ew & (kEwMade | kEwBeforeSteady)) != kEwMade) {
    if (!k.refused[kSrSwitches]) {
      k.first_tail = tail ^ ft;
      k.first_entry = (ew & (kEwMade | kEwBeforeSteady)) ^ kEwMade;
    }
    return StateRefuse(kSrSwitches);
  }
  return StateRefuse((u32(call.tessellation) | call.own_declaration) != 0 || (call.up_vertices && !Ft(ft, kFtSteadyUp)) ? kSrCall : kSrResting);
}
[[gnu::noinline]] int StateRefuseSpecial() {
  ++g_state_objects.special[g_state_objects.said];
  return StateRefuse(kSrSpecial);
}
// The entry of an object's pipeline, an entry having been made since: whether it is the one made for this state yet.
[[gnu::noinline]] bool StateEntryStandsLocked(StateObject &o) {
  FastPipeline &e = *o.entry;
  if (e.pipeline != o.pipeline || e.rs_epoch != o.rs_epoch || e.misc != o.misc || e.vs != o.keep->vs_entry || e.ps != o.keep->ps_entry ||
      e.layout_hash != o.declaration->layout_hash || e.provisional || e.generation != g_fast_pipeline_generation || e.spec_keep != o.keep ||
      e.spec_gen != o.answers)
    return false;
  e.stamp = ++g_fast_pipeline_stamp;  // (used, for the choice of the way to make another in)
  o.pipelines_made = g_state_head.pipelines_made;
  return true;
}
// A draw behind a kept one, with other fields changed than a steady draw's: drawn from its state's object. 1, -1: as SteadyDrawLocked's;
// 0: FastDrawLocked's ('made' as there), and StateHead::want says whether an object is to be made of it.
[[gnu::noinline]] int RestateLocked(const u8 *device_state, const DrawCall &call, const ReplayConstants *replay, const MadeGeometry *&made) {
  FastState &f = g_fast_single;
  StateHead &h = g_state_head;
  StateObjects &k = g_state_objects;
  const ChainHint &chain = g_chain_hint;
  using banjo::renut_gpu::g_draw_switches;
  const u32 fields = chain.fields;
  const uint64_t ft = f.steady_ft, fw = g_draw_switches.w[::banjo::renut_gpu::kDwFastDraw],
                 ew = g_draw_switches.w[::banjo::renut_gpu::kDwEntry];
  StateObject *const before = h.before = h.current;
  h.current = nullptr;
  h.want = 0;
  k.behind_pass = false;
  if (g_draw_switches.w[::banjo::renut_gpu::kDwFastDrawTail] != ft || !fw || (ew & (kEwMade | kEwBeforeSteady)) != kEwMade ||
      (u32(call.tessellation) | call.own_declaration) != 0 || (call.up_vertices && !Ft(ft, kFtSteadyUp)) ||
      (!h.pays.Ask() && !h.pays.Round(k.counts))) [[unlikely]]
    return StateRefuseFirst(call, ft, fw, ew);
  // (The object of the draw behind this state's last one: most often it. Its lines, while the tests below run.)
  StateObject *o = before ? before->next : nullptr;
  if (o) [[likely]] {
    AskStateObject(o);
    if (Ft(ft, kFtStateAhead)) [[likely]]  // port 1881
      AskStateParts(o);
  }
  // (Port 1892: asked again when what is bound or an epoch is not as the kept draw left it.)
  const bool passes = Ft(ft, kFtStatePasses);
  if (f.steady_restate != kRestateYes || (passes && (!SameBytes<sizeof(f.steady_bound)>(f.steady_bound, &g_bound) || StateEpochsMoved(f))))
      [[unlikely]] {
    if (f.steady_restate == kRestateNo || !StateAskLocked(f, ew, fw, device_state))
      return StateRefuseSpecial();
  }
  // The kept draw's targets, and what they hold (FastDrawLocked's targets_changed; the surfaces' epoch is SteadyDrawLocked's to ask).
  const Targets &t = f.targets;
  if (k.behind_pass) {
  } else if (((fields & kFieldTargets) && !(f.target_words_valid &&
                                            SameBytes<16>(device_state + d3d::kDeviceOffsetRenderTargets, f.target_words) &&
                                            std::memcmp(device_state + d3d::kDeviceOffsetRenderTargets + 16,
                                                        reinterpret_cast<const u8 *>(f.target_words) + 16, 4) == 0)) ||
             ((fields & kFieldViewPackets) &&
              (t.depth_dropped || t.depth_kept_smaller || t.depth_larger ||
               (Fw(fw, kFwDropUnusedDepth) && t.depth && t.color_count &&
                (u32(reinterpret_cast<const d3d::Device *>(device_state)->m_ControlPacket.DepthControl) & 3u) == 0u))) ||
             ((fields & kFieldDest) && TargetHeadersMovedLocked(device_state, t))) [[unlikely]] {
    if (!passes)
      return StateRefuse(kSrTargets);
    k.behind_pass = true;
    ++k.passes[kSpOther];
  }
  bool other_targets = false;
  if (k.behind_pass && !RestateTargetsLocked(f, device_state, fields, fw, other_targets)) [[unlikely]]  // port 1892
    return StateRefuse(kSrTargets);
  // The name, and its object.
  if (h.epoch_seen != h.packet_epoch) [[unlikely]] {
    StateWorldMoved();
    o = nullptr;
  }
  if (!f.targets_name && !TargetsNameLocked(f)) [[unlikely]]
    return StateRefuse(kSrTargets);
  u32 predication;
  std::memcpy(&predication, device_state + d3d::kDeviceOffsetPredication, 4);
  state_object::StateName n;
  state_object::ReadName<kStateNameAt>(
      device_state, call.primitive,
      state_object::TargetsWord(f.targets_name, state_object::TileNumber(__builtin_bswap32(predication), g_tile_head)), h.world, n);
  if (o && state_object::SameName(o->name, n)) [[likely]] {
    ++h.pays.by_next;
  } else {
    if (!k.table) [[unlikely]]
      StateObjectsMake();
    const u32 mark = state_object::MarkOf(n);
    o = nullptr;
    for (u32 at = k.table->places.Find(mark); at != StatePlaces::kNone;
         at = k.table->places.Find(mark, at % StatePlaces::kWays + 1))
      if (state_object::SameName(k.table->objects[at].name, n)) {
        o = &k.table->objects[at];
        break;
      }
    if (!o) {
      if (k.table->places.Again(mark)) {
        h.want = mark;
        h.want_at = nullptr;
        k.want = n;
      }
      return StateRefuse(kSrUnknown);
    }
    if (before)
      before->next = o;
  }
  h.want_at = o;
  // What it names besides: the pipeline's entry still the one made for it (looked at when an entry was made since), the spec answers still
  // those it was made with. (A pass of the pixel shader to be looked at, port 1549: below.)
  const SpecKeep &keep = *o->keep;
  __builtin_prefetch(&keep);
  __builtin_prefetch(&o->declaration->layout_hash);
  if (o->pipelines_made != h.pipelines_made) [[unlikely]] {
    if (!StateEntryStandsLocked(*o)) {
      k.want = n;
      h.want = 1;
      return StateRefuse(kSrPipeline);
    }
  }
  if (!keep.valid || keep.answers_gen != o->answers ||
      (keep.dims_epoch != Video::TextureSlotDimsEpochLocked() && !SpecSizesKeptOn())) [[unlikely]] {  // (port 1877: else RestateSettleLocked asks)
    k.want = n;
    h.want = 1;
    return StateRefuse(kSrSpec);
  }
  keep.used_frame = uint16_t(TextureFrameLocked());  // port 1895: these answers are still drawn by (SpecTablePlace)
  if (o->hooked && !HookedFastLocked(*o->ps)) [[unlikely]] {  // port 1892
    k.said = kSpState;
    return StateRefuseSpecial();
  }
  if (o->effect && o->ps->unread_ask && Fw(fw, kFwUnread) && CoverShapeOf(call, true) >= 0) [[unlikely]] {
    // Port 1896: port 1549's look at a pass that mixes textures, as FastDrawLocked has it.
    if (o->ps->unread_ask == 1) {  // (this one's turn: the full path looks)
      k.said = kSpState;
      return StateRefuseSpecial();
    }
    if (!Fw(fw, kFwVerify))  // (else FastDrawLocked, which draws it, counts it)
      --o->ps->unread_ask;
  }
  // (The words the answers are compared by, behind the geometry.)
  __builtin_prefetch(keep.scalars);
  __builtin_prefetch(keep.quads);
  if (Ft(ft, kFtPipelineAsks) && g_bound.pipeline != o->pipeline) [[unlikely]]  // (port 1743)
    plume::Deko3DPrefetchPipeline(o->pipeline);
  // The stages whose constants are pushed for another shader than the draw before's (its literals are in the buffer).
  const ShaderRecord *const drawn_ps = o->depth_only ? nullptr : o->ps;
  const Restate restate{o, (f.vs != o->vs ? 1u : 0u) | ((f.depth_only ? nullptr : f.ps) != drawn_ps ? 2u : 0u), k.behind_pass, other_targets,
                        o->hooked, f.vs != o->vs || f.declaration != o->declaration || f.shader_strides != o->shader_strides, o->keep};
  StateObjectTake(f, *o, device_state, fields, ft);
  if (k.behind_pass) [[unlikely]] {  // (the tiles' rect is in the name, and the viewport put in place is of it)
    f.viewport_tiles = g_tiles.size();
    f.viewport_predication = g_replay_predication;
  }
  const bool verify = Fw(fw, kFwVerify);
  if (verify) [[unlikely]]
    FdlVerifyEntriesStand(0, 0, false, nullptr, nullptr);  // (the draw before's shaders are not the kept state's now)
  const int drawn = SteadyDrawLocked(device_state, call, replay, made, &restate);
  if (!drawn) [[unlikely]] {
    // (FastDrawLocked fills every slot again: it takes the shaders for the draw before's, and a slot bound through a depth resolve may
    // stand for one draw and not for another of the same slots)
    f.textures_valid = false;
    if (restate.other_fetches)
      f.fetch_kept = false;  // (tt_steady_fetch: it would take the draw before's fetch data for this shader's too)
    if (verify && SteadyVerifyArmed()) {  // port 1805: found, as far as the row and the rests go; FastDrawLocked draws it to be compared
      h.current = o;
      ++h.pays.found;
      return 0;
    }
    k.want = n;
    h.want = !verify;
    return StateRefuse(kSrDrawn);
  }
  h.current = o;
  ++h.pays.found;
  k.passed += restate.behind_pass;
  k.effects += o->effect;
  k.composites += o->hooked;
  if (o->next && Ft(ft, kFtStateAhead)) [[likely]]  // port 1881: the draw behind this one's, while this one's work is done
    AskStateObject(o->next);
  return drawn;
}

[[gnu::cold, gnu::noinline]] void StateUnmadeFor(StateUnmade why) { ++g_state_objects.unmade[why]; }
// FastDrawLocked drew the draw 'want' names: its answers made an object, when they are ones that stand for every draw of the name.
// (Port 1897: called in front of a composite's hook, so that nothing the hook binds is in it, else behind the draw.)
[[gnu::noinline]] void StateObjectNoteLocked() {
  FastState &f = g_fast_single;
  StateHead &h = g_state_head;
  StateObjects &k = g_state_objects;
  StateObject *const before = h.before;
  const u32 mark = std::exchange(h.want, 0u);
  if (!mark || !f.valid || f.steady_seq == 0 || f.steady_seq != g_chain_hint.seq || f.seq != f.steady_seq ||
      h.epoch_seen != h.packet_epoch)
    return StateUnmadeFor(kUmDraw);
  const uint64_t ft = f.steady_ft, fw = ::banjo::renut_gpu::g_draw_switches.w[::banjo::renut_gpu::kDwFastDraw];
  if (k.fw != fw || k.ft != ft)
    return StateUnmadeFor(kUmSwitches);
  if (!SteadyMakeLocked(f, ::banjo::renut_gpu::g_draw_switches.w[::banjo::renut_gpu::kDwEntry], Ft(ft, kFtStatePasses)))
    return StateUnmadeFor(kUmSteady);
  if (f.hooked)  // port 1892
    f.steady_headers = kSteadyNotMade;  // (made for the object: a steady draw behind this one would run no hook)
  if ((f.targets_name ? f.targets_name : TargetsNameLocked(f)) != (k.want.targets & state_object::kTargetsMost) || k.want.world != h.world)
    return StateUnmadeFor(kUmTargets);  // (other targets than when it was named)
  const auto *const keep = static_cast<const SpecKeep *>(f.spec_held_keep);  // (SteadyMakeLocked: there)
  const uintptr_t at = uintptr_t(f.kp) - offsetof(FastPipeline, key) - uintptr_t(g_fast_pipelines);
  if (at >= sizeof(g_fast_pipelines) || at % sizeof(FastPipeline) != 0)
    return StateUnmadeFor(kUmEntry);
  FastPipeline &e = g_fast_pipelines[at / sizeof(FastPipeline)];
  const u32 declaration_va = __builtin_bswap32(std::bit_cast<u32>(k.want.declaration));
  if (e.pipeline != f.pipeline || e.provisional || e.generation != g_fast_pipeline_generation || e.rs_epoch != f.rs_epoch ||
      e.misc != f.key_misc || keep->vs_entry != e.vs || keep->ps_entry != e.ps)
    return StateUnmadeFor(kUmEntry);
  if (f.key_spec_kp != f.kp || f.key_spec_keep != keep || f.key_spec_answers != keep->answers_gen || !keep->valid || !keep->answers_gen ||
      (keep->bound_fetches && !Ft(ft, kFtSteadyFetch)))
    return StateUnmadeFor(kUmSpec);
  const bool kinds = g_draw_sc_clip_plane || g_fetch_3d_mask != 0;  // port 1930
  if ((kinds && !StateKindsOn()) || g_draw_cube_mask != 0 || (f.kp_hot.notes & KeyHot::kNotePointSprite) ||
      f.export_none || (declaration_va && declaration_va == Video::GuestDevice() + kDeviceDeclarationOffset))
    return StateUnmadeFor(kUmSpecial);
  const bool effect = f.ps && (f.ps->copies_fetch >= 0 || f.ps->unseen || f.ps->unread_ask);
  if (effect && !Ft(ft, kFtStatePassShaders))  // (port 1896)
    return StateUnmadeFor(kUmShader);
  if (!f.viewport_made)
    return StateUnmadeFor(kUmViewport);  // (port 1893: a host packet's, or behind a draw of the full way with the switch off)
  if (!h.want_at) {
    const u32 keep_at = before ? u32(before - k.table->objects) : StatePlaces::kNone;
    h.want_at = &k.table->objects[k.table->places.Take(mark, keep_at)];
    h.want_at->next = nullptr;
  }
  e.spec_keep = keep;  // (FastDrawLocked found the key to agree with these answers: FastState::key_spec_keep)
  e.spec_gen = keep->answers_gen;
  StateObject &o = *h.want_at;
  o.name = k.want;
  o.keep = const_cast<SpecKeep *>(keep);
  o.answers = keep->answers_gen;
  o.entry = &e;
  o.vs = f.vs;
  o.ps = f.ps;
  o.declaration = f.declaration;
  o.shader_strides = f.shader_strides;
  o.vs_groups = f.steady_vs_groups;
  o.ps_groups = f.steady_ps_groups;
  o.host_vs = f.host_vs;
  o.host_ps = f.host_ps;
  o.pipeline = f.pipeline;
  o.rs_epoch = f.rs_epoch;
  o.viewport_made = f.viewport_made;
  o.chunks[0] = f.steady_chunks[0];
  o.chunks[1] = f.steady_chunks[1];
  o.misc = f.key_misc;
  o.texture_mask = f.draw_texture_mask;
  o.alpha_func = f.alpha_test_func;
  o.alpha_threshold = DrawSharedLocked().alpha_threshold;
  o.base = f.steady_base;
  o.depth_writes = f.steady_depth_writes;
  o.depth_restore = f.steady_depth_restore;
  o.vs_texture_fetch = f.vs_texture_fetch;
  o.fetch = f.steady_fetch;
  o.hooked = f.hooked;
  o.effect = effect;  // (all three are the shader's for good, and unread_ask never 0 again when it was not)
  o.declaration_from_va = f.declaration_from_va;
  o.depth_only = f.depth_only;
  o.depth_readonly = g_handover_depth_readonly;
  o.blend_used = f.blend_used;
  o.hot = f.kp_hot;
  o.pipelines_made = h.pipelines_made;
  o.fetch_3d = g_fetch_3d_mask;
  o.viewport = f.viewport;
  h.current = &o;
  if (before)
    before->next = &o;
  ++k.made;
  k.made_kinds += kinds;
}
// The 10 s line's words.
std::string StateObjectsReport() {
  StateObjects &k = g_state_objects;
  g_state_head.pays.Fold(k.counts);
  u32 refused = 0;
  for (const u32 n : k.refused)
    refused += n;
  if (!k.counts.found && !refused)
    return {};
  std::string out = fmt::format(" by their state's object (renut_state_objects): {} ({} of them the one expected, {} with textures filled), "
                                "{} objects made ({} with a clip plane or a volume texture); not:", k.counts.found, k.counts.by_next,
                                std::exchange(g_restated_fills, 0u), k.made, std::exchange(k.made_kinds, 0u));
  if (Ft(g_fast_single.steady_ft, kFtStatePasses))  // port 1892
    out.insert(out.size() - 5, fmt::format(" {} of them behind something else than a draw (renut_state_passes), {} with a shader that copies, blurs "
                                           "or mixes textures (renut_state_pass_shaders, A/B 1294), {} composites (renut_state_before_hook, A/B 1294),", k.passed,
                                           std::exchange(k.effects, 0u), std::exchange(k.composites, 0u)));
  // A list of counts with their names, those that are none left out.
  const auto list = [&out](const u32 *counts, const char *const *names, u32 n) {
    const char *before = " (";
    for (u32 i = 0; i < n; ++i)
      if (counts[i])
        out += fmt::format("{}{} {}", std::exchange(before, ", "), names[i], counts[i]);
    if (*before == ',')
      out += ')';
  };
  for (u32 i = 0; i < kSrCount; ++i) {
    if (!k.refused[i])
      continue;
    out += fmt::format(" {} {}", kStateRefused[i], k.refused[i]);
    if (i == kSrSwitches)
      out += fmt::format(" (the first: tail bits {:X}, entry bits {:X})", k.first_tail, k.first_entry);
    if (i == kSrSpecial)
      list(k.special, kStateSpecial, kSpCount);
    out += ',';
  }
  u32 unmade = 0;
  for (const u32 n : k.unmade)
    unmade += n;
  if (unmade) {
    out += fmt::format(" objects not made {}", unmade);
    list(k.unmade, kStateUnmade, kUmCount);
    out += ',';
  }
  if (const u32 n = std::accumulate(std::begin(k.passes), std::end(k.passes), 0u)) {  // port 1892
    out += " what stood before a draw that asked";
    list(k.passes, kStateSpecial, kSpCount);
    out += ',';
  }
  if (const u32 n = std::exchange(g_viewport_numbers_again, 0u))  // port 1893
    out += fmt::format(" a viewport's number asked for again behind {} full draws (renut_viewport_number_again),", n);
  std::fill(std::begin(k.passes), std::end(k.passes), 0u);
  k.passed = 0;
  k.counts = {};
  k.made = 0;
  std::fill(std::begin(k.refused), std::end(k.refused), 0u);
  std::fill(std::begin(k.special), std::end(k.special), 0u);
  std::fill(std::begin(k.unmade), std::end(k.unmade), 0u);
  return out;
}
