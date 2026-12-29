/**
 * @file    gpu/d3d/hooks/shader.cpp
 * @brief   Shader creation. The renderer owns the shader objects: each is a
 *          record keyed to its XenosRecomp cache entry by container hash.
 *
 * The ~150 shaders N&B compiles from HLSL at boot (hcg*ShaderCreateByHlsl)
 * reach D3DDevice_CreateVertexShader/CreatePixelShader too, so a cache miss
 * here is captured to disk for the next shader cache build.
 *
 * Shaders loaded with asset bundles are D3D objects the bundle already holds,
 * set up in place by XGRegisterVertexShader/XGRegisterPixelShader. Those stay
 * guest objects; the host side is kept per object address, keyed by the same
 * container hash.
 */
#include <algorithm>
#include <rex/latched_switch.h>  // port 459
#include <atomic>
#include "renut_engine/gpu/backend/latched_switch.h"  // ssasr-nx (2026-11-27, loads batch L107)
#include <cstring>
#include <deque>
#include <map>  // S4ep2-XBLA-nx: DeclarationWithShaderInputsLocked
#include <memory>
#include <mutex>
#include <shared_mutex>  // blur-nx (2026-11-13, #13's fix)
#include <tuple>  // S4ep2-XBLA-nx: DeclarationWithShaderInputsLocked
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>

#include "renut_engine/gpu/banjo_renut_select.h"
#include <rex/types.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"  // port 1554: g_ab_off_plain
#include "renut_engine/gpu/d3d/hooks/shader_order.h"  // port 1554
#include "renut_engine/gpu/d3d/state_census.h"  // port 1640
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/draw_cover_rule.h"  // port 1175
#include "renut_engine/gpu/render/alpha_rule.h"  // port 1547
#include "renut_engine/gpu/render/unseen_rule.h"  // port 1538
#include "renut_engine/gpu/render/guest_declaration_rule.h"  // port 1088 (tested: tools/tests/guest_declaration_rule_test.cpp)
#include "renut_engine/gpu/render/own_declaration_rule.h"  // port 1183
#include "renut_engine/gpu/guest/command_buffers.h"  // banjo-nx (2026-10-27): NoteShaderSortKey
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/queued.h"  // port 1419: NoPlainDraws
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/guest/resources.h"

// renut-ultimate (2026-11-20, port 196): TFU-nx's (via S4ep1-nx, github.com/FurryLilManChild/S4ep1-nx, GPL-3.0).
// Port 415 (Fable 2 NX): a declaration record's guest-visible fields (guest/resources.h VertexDeclarationRecord).
REXCVAR_DEFINE_BOOL(renut_declaration_guest_fields, true, "Renut",
                    "A vertex declaration made by CreateVertexDeclaration shows the guest its element count (+24) and "
                    "elements (+52) as the original D3D object does (Fable 2 NX: its declaration builder wrote past its "
                    "table from Renut's host fields). false: those words stay 0")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// tabletennis-nx (2026-12-19): for a game whose own code holds an inlined copy of the declaration's Release.
REXCVAR_DEFINE_BOOL(renut_declaration_kept_reference, false, "Renut",
                    "CreateVertexDeclaration hands out a declaration with one reference more, which Renut keeps, so a game "
                    "that releases it through its own inlined Release (Direct3D linked as D3D9LTCG; RAGE's declaration "
                    "cache in Table Tennis) never takes the count to 0 and frees Renut's record with the guest's "
                    "XMemFree (a crash in the character select). Costs one record a declaration that would have been freed")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_renut_shader_get_function, false, "Banjo/Enhancements",
                    "Keep each shader's container (its virtual and physical parts) when it is made, for "
                    "D3D{Vertex,Pixel}Shader_GetFunction_hook (a game that reads its shaders' microcode back, as "
                    "TFU-nx's does). On only in a port that binds those hooks; off, nothing is kept");
#include "renut_engine/gpu/lean_mutex.h"  // blur-nx (2026-11-17, audit #8)
#include "renut_engine/gpu/render/pipeline.h"
#include "renut_engine/gpu/render/shader_library.h"
#include "renut_engine/gpu/render/textures.h"  // port 1554: TextureFrameLocked
#include "renut_engine/gpu/backend/video.h"

using namespace renut::gpu;

REXCVAR_DEFINE_INT32(banjo_renut_shader_reuse, 128, "Banjo/Enhancements",
                     "Renut's renderer (2026-10-23, batch 6): the host shaders of this many shader objects the game "
                     "destroyed are kept, and given to the next object of the same shader instead of a new one (on "
                     "deko3d each new one unpacked and parsed its GLSL on the render thread: N&B destroys and makes "
                     "shader objects all the time while it streams the level). 0: none kept")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_shared_host_shaders, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-28, per-draw night): the live shader objects of one shader share one host "
                    "shader (N&B makes a shader object per mesh, many alive at once with the same shader: each unpacked "
                    "and parsed its GLSL on the render thread, kept its own copy of it and compiled its own variants). "
                    "false: one host shader an object, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_bindings_lockfree, true, "Banjo/Enhancements",
                    "blur-nx (2026-11-17, the 24-hour run): every draw's recorded bind (banjo_renut_recorded_binds: "
                    "LastBindingOf, on each recorded op and each queued draw) and the render thread's bind of it read "
                    "from tables written under the binds' lock, not under the lock (the frame jobs waited 12 % of their "
                    "racing time on a lock inside NewOp: this one, ~25,000 times a second). Off: the lock every time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_in_place_memo, true, "Banjo/Enhancements",
                    "blur-nx (2026-11-17, the 24-hour run): the narrowed captures' shader lookups (InPlaceShaderEntry, "
                    "two a Begin*Vertices draw) answered from a small per-thread memo while no shader was registered or "
                    "destroyed since, instead of a shared lock each (Game Master spent 1.2 % of its racing time in that "
                    "lock's unlock). Off: the lock every time, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_recorded_binds, true, "Banjo/Renut",
                    "halo3-nx (2026-11-03, from sasrt-nx's sasrt_renut_recorded_binds): each draw keeps the "
                    "D3DVertexShader_Bind its shader had when the game made the draw. Halo 3 records its draws at load, "
                    "so at a replay the last bind queued may be another mesh's layout. Off: the last bind queued")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_shader_order, true, "Renut",
                    "Renut's renderer: a frame's shaders are kept in the order the frame before looked them up, and found at the next "
                    "place there instead of in the 512 KB table (port 1554). The same answers. In-run A/B 1023. false: always the table")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_shader_record_look, true, "Renut",
                    "Renut's renderer: whether a shader's address is one of its own live records is asked of the record (a mark on its "
                    "first line, which every user reads next), not of a table's line first; the record also keeps its shader's last "
                    "bind (port 1640). The same answers. In-run A/B 1140. false: the tables, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_shader_record_look_check, false, "Renut",
                    "Port 1640's check (off): the tables answer, and each answer is compared with what the record says; a difference "
                    "is logged")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-12-18, A/B 705): read by backend/queued.cpp (RefreshDrawHot).
REXCVAR_DEFINE_BOOL(renut_binding_probes_relaxed, true, "Renut",
                    "Renut's renderer: the vertex shader binding table's probes as plain loads with one acquire fence "
                    "after them. Exact. In-run A/B 705")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {

// banjo-nx (2026-10-23, batch 6, banjo_renut_shader_reuse): host shaders of destroyed shader records, by their cache
// entry (one host shader is made from the entry alone: CreateCachedShader), the least recently kept going first. A host
// shader is immutable once made but for the variants it compiles; the pipelines keep their own compiled code and the
// compile jobs their own GLSL, so handing one to a new record is what making it again would give. State.mutex.
struct KeptShader {
  const ShaderCacheEntry *entry = nullptr;
  std::unique_ptr<plume::RenderShader> host;
  uint64_t stamp = 0;
};
// Never destroyed (left at exit, after the device is gone).
std::vector<KeptShader> &g_kept_shaders = *new std::vector<KeptShader>();
uint64_t g_kept_stamp = 0;

u32 KeptShaderCap() {
  static const u32 cap = u32(std::max(0, REXCVAR_GET(banjo_renut_shader_reuse)));
  return cap;
}

void KeepShader(const ShaderCacheEntry *entry, std::unique_ptr<plume::RenderShader> host) {
  const u32 cap = KeptShaderCap();
  if (!entry || !host || !cap)
    return;
  KeptShader *slot = nullptr;
  for (KeptShader &k : g_kept_shaders) {
    if (k.entry == entry) {  // one of each is enough
      slot = &k;
      break;
    }
  }
  if (!slot && g_kept_shaders.size() < cap)
    slot = &g_kept_shaders.emplace_back();
  if (!slot) {
    slot = &g_kept_shaders.front();
    for (KeptShader &k : g_kept_shaders)
      if (k.stamp < slot->stamp)
        slot = &k;
  }
  slot->entry = entry;
  slot->host = std::move(host);
  slot->stamp = ++g_kept_stamp;
}

std::unique_ptr<plume::RenderShader> TakeKeptShader(const ShaderCacheEntry *entry) {
  for (KeptShader &k : g_kept_shaders) {
    if (k.entry == entry && k.host) {
      k.entry = nullptr;
      k.stamp = 0;
      return std::move(k.host);
    }
  }
  return nullptr;
}

// banjo-nx (2026-10-28, per-draw night, banjo_renut_shared_host_shaders): the host shaders the live records use, with
// the count of records using each, keyed by the cache entry (by the record itself with the switch off). A record's
// 'host' points into it; its release (ReleaseHostShader) hands the last record's host to KeepShader. Its own lock (the
// records are made and released on the render thread and on the game's threads, under State.mutex mostly).
struct LiveHost {
  std::unique_ptr<plume::RenderShader> shader;
  u32 records = 0;
};
// Never destroyed (left at exit, after the device is gone), as g_kept_shaders.
std::unordered_map<const void *, LiveHost> &g_live_hosts = *new std::unordered_map<const void *, LiveHost>();
std::mutex g_live_hosts_mutex;
uint64_t g_hosts_made = 0, g_hosts_shared = 0, g_hosts_kept = 0;

bool SharedHostShadersOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_renut_shared_host_shaders)); });
  return on;
}
const void *LiveHostKey(const ShaderRecord *record) {
  return SharedHostShadersOn() ? static_cast<const void *>(record->entry) : static_cast<const void *>(record);
}

// The last record's host to KeepShader; the record's pointer cleared. Under the record's host_mutex.
void ReleaseHostShader(ShaderRecord *record) {
  if (!record || !record->host)
    return;
  InvalidateHostPacketsLocked();  // banjo-nx (2026-10-28, host packets): a packet may hold this host shader
  std::unique_ptr<plume::RenderShader> last;
  {
    std::lock_guard lock(g_live_hosts_mutex);
    auto it = g_live_hosts.find(LiveHostKey(record));
    if (it != g_live_hosts.end() && it->second.shader.get() == record->host && --it->second.records == 0) {
      last = std::move(it->second.shader);
      g_live_hosts.erase(it);
    }
  }
  record->host = nullptr;
  KeepShader(record->entry, std::move(last));
}

// Where D3DDevice_CreateVertexShader / CreatePixelShader (0x826377C0 /
// 0x826375D8) lay out a shader object: the container's virtual part copied
// after the D3D header, and a pointer to its physical part (literal constants
// and microcode). Objects in bundles have the same layout.
constexpr u32 kVertexShaderContainer = 0x368;
constexpr u32 kVertexShaderPhysical = 0x20;
constexpr u32 kPixelShaderContainer = 0x28;
constexpr u32 kPixelShaderPhysical = 0x18;

// Guest shader objects registered in place, by object address. The render
// thread's (State.mutex).
std::unordered_map<u32, std::unique_ptr<ShaderRecord>> g_guest_shaders;

// Recent FindShaderLocked results (two lookups a draw otherwise, one under a
// shared lock). An entry goes when its shader does (ForgetShader): both kinds
// are destroyed on the render thread, the only user, so a memo'd record is
// alive. (Checking the record registry's generation instead missed whenever
// any record came or went, which busy levels do all the time.) State.mutex.
// A miss is kept too (record null): draws keep binding addresses that are no
// shader of the kind (depth-only passes), and those cost a registry lookup and
// a map search a draw. A shader made at an address forgets it first (both are
// in order with the draws on the render thread). va 0 is an empty entry
// (FindShaderLocked never looks it up).
struct ShaderMemo {
  u32 va = 0;
  ShaderRecord *record = nullptr;
};
// A table per kind, a set of four entries per cache line, the most recent
// first. A single direct-mapped table for both kinds had the shaders of a busy
// level (Showdown Town binds hundreds a frame) evicting each other every frame,
// and each miss was a registry lookup and a map search.
constexpr u32 kShaderMemoWays = 4;
// banjo-nx (2026-10-28, per-draw night): 4,096 sets a kind (1,024): N&B makes a shader object per mesh (69-72 % of the
// city's draws bind another address), more than the 4,096 entries a kind held; a miss is a registry lookup under its
// lock. 512 KB of static memory, not the heap.
constexpr u32 kShaderMemoSetBits = 12;
struct alignas(64) ShaderMemoSet {
  ShaderMemo way[kShaderMemoWays];
};
static_assert(sizeof(ShaderMemoSet) == 64);
ShaderMemoSet g_shader_memo[2][1u << kShaderMemoSetBits];

u32 KindIndex(RecordKind kind) {
  return kind == RecordKind::PixelShader ? 1 : 0;
}

ShaderMemoSet &ShaderMemoSetFor(u32 kind_index, u32 shader_va) {
  return g_shader_memo[kind_index][(shader_va * 0x9E3779B1u) >> (32 - kShaderMemoSetBits)];
}

// The last shader found of each kind: consecutive draws mostly keep their
// shaders, and this is one compare where the memo is a cache miss.
ShaderMemo g_last_shader[2];
// Port 1554: and a frame's changes of each kind in their order (shader_order.h).
ShaderOrder<ShaderRecord> g_shader_order[2];
bool ShaderOrderOn() {
  static std::atomic<int8_t> slot{0};
  return ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(renut_shader_order)); }) && banjo::renut_gpu::g_ab_off_plain != 1023;
}

void ForgetShader(u32 shader_va) {
  for (u32 kind = 0; kind < 2; ++kind) {
    for (ShaderMemo &memo : ShaderMemoSetFor(kind, shader_va).way) {
      if (memo.va == shader_va)
        memo = {};
    }
    if (g_last_shader[kind].va == shader_va)
      g_last_shader[kind] = {};
    g_shader_order[kind].Forget();  // (port 1554: with the key off too)
  }
}

} // namespace

namespace renut::gpu {

ShaderLookSpan g_shader_look;  // port 1640

namespace {
// Port 1640's check (renut_shader_record_look_check): the same look as ShaderRecordAt's, whatever g_shader_look says; the answer of
// the tables beside it. A shader made while draws queued before it still name its address is there for the look and not yet for the
// memo (its ForgetShader is on its way): 'late', counted apart.
bool g_look_check = false;
[[gnu::cold, gnu::noinline]] void CheckShaderLook(const char *what, u32 shader_va, u64 tables, u64 record, bool late) {
  static std::atomic<u32> asked{0}, wrong{0}, later{0};
  const u32 n = asked.fetch_add(1, std::memory_order_relaxed) + 1;
  if (tables != record) {
    std::atomic<u32> &count = late ? later : wrong;
    if (count.fetch_add(1, std::memory_order_relaxed) < 16)
      RGPU_WARN("[shader look] {} of {:08X}: the tables say {:X}, the record {:X}{}", what, shader_va, tables, record,
                late ? " (made after the draw was queued)" : "");
  }
  if ((n & 0xFFFFF) == 0)
    RGPU_INFO("[shader look] {} answers compared, {} different, {} of a shader newer than its draw", n, wrong.load(), later.load());
}
[[gnu::cold, gnu::noinline]] ShaderRecord *CheckRecordAt(u32 shader_va, RecordKind kind) {
  const ShaderLookSpan &look = g_shader_look;
  static const u32 granules = [] {
    u32 base = 0, bytes = 0;
    void *host = nullptr;
    return records::HeapBlock(&base, &bytes, &host) ? ShaderLookGranules(bytes, kLookRecordBytes) : 0u;
  }();
  if (!look.bias || !ShaderLookInside(shader_va, look.base, granules))
    return nullptr;
  auto *const record = reinterpret_cast<ShaderRecord *>(look.bias + shader_va);
  return __atomic_load_n(&record->look_mark, __ATOMIC_ACQUIRE) == ShaderLookMark(shader_va, u32(kind)) ? record : nullptr;
}
[[gnu::cold, gnu::noinline]] void CheckLastBinding(u32 shader_va, u32 id) {
  if (const ShaderRecord *const own = CheckRecordAt(shader_va, RecordKind::VertexShader))
    CheckShaderLook("the last bind", shader_va, id, __atomic_load_n(&own->last_binding, __ATOMIC_ACQUIRE), false);
}
}  // namespace

// Port 1640: only once the first shader is ready (ReadyShaderRecord): whoever has a shader's address has seen the block then.
void SyncShaderLook() {
  ShaderLookSpan &look = g_shader_look;
  if (!look.bias)
    return;
  u32 base = 0, bytes = 0;
  void *host = nullptr;
  const bool on = REXCVAR_GET(renut_shader_record_look) && !g_look_check && banjo::renut_gpu::g_ab_off_plain != 1140 &&
                  records::HeapBlock(&base, &bytes, &host);
  __atomic_store_n(&look.granules, on ? ShaderLookGranules(bytes, kLookRecordBytes) : 0u, __ATOMIC_RELEASE);
}
namespace {
void StartRecordLook() {  // the first record that carries a mark is ready
  if (g_shader_look.bias) [[likely]]
    return;
  u32 base = 0, bytes = 0;
  void *host = nullptr;
  if (!records::HeapBlock(&base, &bytes, &host))
    return;
  g_look_check = REXCVAR_GET(renut_shader_record_look_check);
  g_shader_look.base = base;
  __atomic_store_n(&g_shader_look.bias, static_cast<uint8_t *>(host) - base, __ATOMIC_RELEASE);
  SyncShaderLook();
}
}  // namespace
[[gnu::noinline]] VertexDeclarationRecord *FindDeclarationInRegistry(u32 va) {  // port 1642
  if (!records::IsKind(va, RecordKind::VertexDeclaration))
    return nullptr;
  auto *const record = GuestPtr<VertexDeclarationRecord>(va);
  if (g_look_check) [[unlikely]]
    CheckShaderLook("the declaration", va, ShaderLookMark(va, u32(RecordKind::VertexDeclaration)), record->look_mark, false);
  return record;
}

namespace state_census {
std::string Report(double seconds) {
  if (!host_batch::CensusOn() || seconds <= 0.0)
    return {};
  uint64_t c[kCountCount];
  for (u32 i = 0; i < kCountCount; ++i)
    c[i] = g_count[i].exchange(0, std::memory_order_relaxed);
  const auto per_s = [seconds](uint64_t n) { return double(n) / seconds; };
  double s[10];  // (port 1720, code_ahead.h's CodeSite)
  for (u32 i = 0; i < 10; ++i)
    s[i] = per_s(g_site[i].exchange(0, std::memory_order_relaxed));
  return fmt::format("shaders by their record {:.0f}/s, by the tables {:.0f}/s; last binds {:.0f} and {:.0f}; registers read {:.0f} and "
                     "{:.0f}; seldom calls: target {:.0f}, depth {:.0f}, surface {:.0f}, viewport {:.0f}, predication {:.0f}, clear {:.0f}, "
                     "resolve {:.0f}, kick {:.0f}, swap {:.0f}; the code of {:.0f} asked for ahead; headers {:.0f}, looked for {:.0f}; "
                     "counts {:.0f}, looked for {:.0f}",
                     per_s(c[kShaderRecord]), per_s(c[kShaderElsewhere]), per_s(c[kBindRecord]), per_s(c[kBindTable]),
                     per_s(c[kReadsRecord]), per_s(c[kReadsTable]), s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9],
                     per_s(c[kCodeAsked]), per_s(c[kHeaderCalls]), per_s(c[kHeaderLooked]), per_s(c[kRefCalls]), per_s(c[kRefLooked]));
}
}  // namespace state_census

// banjo-nx (2026-10-23, render-thread round): the lines FindShaderLocked will read for the next draw's shader, fetched
// a draw ahead (command_buffers.cpp Replay): the memo set, or with the shader the last one, its record and entry.
// Prefetches only: the memo is not reordered.
void PrefetchShaderLocked(u32 shader_va, RecordKind kind) {
  if (!shader_va)
    return;
  if (AskShaderRecord(shader_va)) {  // port 1640: the record is all it will read
    __builtin_prefetch(g_shader_look.bias + shader_va + 64);  // the draw summary (port 1741: two lines are all)
    return;
  }
  const u32 kind_index = KindIndex(kind);
  const ShaderMemo &last = g_last_shader[kind_index];
  if (last.va == shader_va) {
    if (last.record)
      AskShaderLines(last.record);  // (port 1741: with the draw summary; its cache entry is not read)
    return;
  }
  // (port 1554: not the set of a shader that is found without it, a trip for nothing)
  if (ShaderRecord *soon; ShaderOrderOn() && g_shader_order[kind_index].Soon(shader_va, soon))
    return;
  __builtin_prefetch(&ShaderMemoSetFor(kind_index, shader_va));
}

// banjo-nx (2026-10-27, the replay stream's second stage): when the memo already holds the shader (its set fetched an op
// before by PrefetchShaderLocked), the record's lines the draw reads first (the draw summary with them). A look only:
// the memo is not reordered and a shader not in it is left to FindShaderLocked.
void PrefetchShaderRecordLocked(u32 shader_va, RecordKind kind) {
  if (!shader_va)
    return;
  const u32 kind_index = KindIndex(kind);
  const ShaderRecord *record = nullptr;
  if (AskShaderRecord(shader_va))  // port 1640
    record = reinterpret_cast<const ShaderRecord *>(g_shader_look.bias + shader_va);
  else if (g_last_shader[kind_index].va == shader_va) {
    record = g_last_shader[kind_index].record;
  } else if (ShaderRecord *soon; ShaderOrderOn() && g_shader_order[kind_index].Soon(shader_va, soon)) {  // port 1554
    record = soon;
  } else {
    for (const ShaderMemo &memo : ShaderMemoSetFor(kind_index, shader_va).way) {
      if (memo.va == shader_va) {
        record = memo.record;
        break;
      }
    }
  }
  if (record)
    AskShaderLines(record);  // (port 1741: three before)
}

void PrefetchShaderRecordAt(u32 shader_va) {
  if (const char *r = GuestPtr<const char>(shader_va)) {
    __builtin_prefetch(r);        // a shader's: its hash, cache entry
    __builtin_prefetch(r + 64);   // its host shader and draw summary
    __builtin_prefetch(r + 128);  // (a declaration's: this is asked for one too)
  }
}
void PrefetchShaderBehind(u32 shader_va) {
  const auto *r = GuestPtr<const ShaderRecord>(shader_va);
  if (!r || r->self_va != shader_va)
    return;  // not one of our records (a guest object's bytes)
  if (const char *e = reinterpret_cast<const char *>(r->entry)) {
    __builtin_prefetch(e);
    __builtin_prefetch(e + 64);
  }
  if (const char *d = reinterpret_cast<const char *>(r->bound_declaration.get())) {
    __builtin_prefetch(d);
    __builtin_prefetch(d + 64);
    __builtin_prefetch(d + 128);
  }
}

// blur-nx (2026-11-13, #13's fix, banjo_renut_deferred_narrow): g_guest_shaders as the game threads changed it (every
// shader of Blur's is an in-place one: a narrowed capture looked in the record registry alone, and none was narrowed).
// The render thread's item for the same change is queued first (RegisterGuestShader, D3DResource_Destroy_hook).
namespace {
struct InPlaceShader {
  RecordKind kind;
  const ShaderCacheEntry *entry;
};
LeanSharedMutex g_in_place_mutex;  // blur-nx (2026-11-17, audit #8, blur_renut_lean_rwlock): was std::shared_mutex
std::unordered_map<u32, InPlaceShader> g_in_place;
// blur-nx (2026-11-17, blur_renut_in_place_memo): bumped under the lock at every change of g_in_place; a thread's memo
// answers while the generation it was made at is still the current one: the map then gives the same answer. A change
// made on another thread at the same moment is ordered with the lookup by nothing, with or without the lock (the
// header's comment: the change's render-thread item is queued before it), so the memo answers as the lock would have.
std::atomic<uint64_t> g_in_place_generation{1};
struct InPlaceMemo {
  uint64_t generation = 0;
  u32 shader_va = 0;
  RecordKind kind{};
  bool found = false;
  const ShaderCacheEntry *entry = nullptr;
};
constexpr u32 kInPlaceMemoSlots = 16;
thread_local InPlaceMemo t_in_place_memo[kInPlaceMemoSlots];
}  // namespace

bool InPlaceShaderEntry(u32 shader_va, RecordKind kind, const ShaderCacheEntry **entry) {
  static std::atomic<int8_t> memo_on_latch{0};  // port 459: latched without a guard
  const bool memo_on = ::rex::LatchedFlag(memo_on_latch, [&] { return bool(REXCVAR_GET(blur_renut_in_place_memo)); });
  uint64_t generation = 0;
  InPlaceMemo *memo = nullptr;
  if (memo_on) {
    generation = g_in_place_generation.load(std::memory_order_acquire);
    memo = &t_in_place_memo[(shader_va * 2654435761u) >> 28];
    if (memo->generation == generation && memo->shader_va == shader_va && memo->kind == kind) {
      if (memo->found)
        *entry = memo->entry;
      return memo->found;
    }
  }
  std::shared_lock lock(g_in_place_mutex);
  const auto it = g_in_place.find(shader_va);
  const bool found = it != g_in_place.end() && it->second.kind == kind;
  if (found)
    *entry = it->second.entry;
  if (memo)
    *memo = {generation, shader_va, kind, found, found ? it->second.entry : nullptr};
  return found;
}

void ForgetInPlaceShader(u32 shader_va) {
  std::unique_lock lock(g_in_place_mutex);
  g_in_place.erase(shader_va);
  g_in_place_generation.fetch_add(1, std::memory_order_acq_rel);  // blur-nx (2026-11-17)
}

void NoteInPlaceShader(u32 shader_va, RecordKind kind, const ShaderCacheEntry *entry) {
  std::unique_lock lock(g_in_place_mutex);
  g_in_place[shader_va] = {kind, entry};
  g_in_place_generation.fetch_add(1, std::memory_order_acq_rel);  // blur-nx (2026-11-17)
}

// Port 1640: the ways of an address that is no live record of the renderer's own (a shader in place, none at all), or all with the
// look off; as FindShaderLocked was.
static ShaderRecord *FindShaderInTables(u32 shader_va, RecordKind kind) {
  const u32 kind_index = KindIndex(kind);
  ShaderMemo &last = g_last_shader[kind_index];
  if (last.va == shader_va)
    return last.record;
  // Port 1554: the next of the frame's shaders (the memo's set is a trip to memory at each change of shader).
  ShaderOrder<ShaderRecord> &order = g_shader_order[kind_index];
  const bool order_on = ShaderOrderOn();
  if (order_on) [[likely]] {
    ShaderRecord *record;
    if (order.Next(shader_va, record) || order.Look(shader_va, TextureFrameLocked(), record)) [[likely]] {
      last = {shader_va, record};
      return record;
    }
  }
  ShaderMemo *ways = ShaderMemoSetFor(kind_index, shader_va).way;
  u32 hit = 0;
  while (hit < kShaderMemoWays && ways[hit].va != shader_va)
    ++hit;
  ShaderMemo found;
  if (hit < kShaderMemoWays) {
    found = ways[hit];
  } else {
    hit = kShaderMemoWays - 1;  // the least recent goes
    ShaderRecord *record = FindRecord<ShaderRecord>(shader_va, kind);
    if (!record) {
      auto it = g_guest_shaders.find(shader_va);
      record = it != g_guest_shaders.end() && it->second->kind == kind ? it->second.get() : nullptr;
    }
    found = {shader_va, record};
  }
  for (u32 i = hit; i > 0; --i)
    ways[i] = ways[i - 1];
  ways[0] = found;
  last = found;
  if (order_on)
    order.Keep(shader_va, found.record);
  return found.record;
}
ShaderRecord *FindShaderElsewhereLocked(u32 shader_va, RecordKind kind) {
  if (!shader_va)
    return nullptr;
  state_census::Add(state_census::kShaderElsewhere);
  ShaderRecord *const record = FindShaderInTables(shader_va, kind);
  if (g_look_check) [[unlikely]] {
    if (ShaderRecord *const own = CheckRecordAt(shader_va, kind); own || (record && FindRecord<ShaderRecord>(shader_va, kind) == record))
      CheckShaderLook("the shader", shader_va, u64(uintptr_t(record)), u64(uintptr_t(own)), !record);
  }
  return record;
}

void ReleaseGuestShaderLocked(u32 shader_va) {
  auto it = g_guest_shaders.find(shader_va);
  if (it == g_guest_shaders.end())
    return;
  if (ShaderRecord *record = it->second.get()) {  // banjo-nx (2026-10-23, batch 6): its host shader kept
    // Port 1603 (2026-12-27; a fault): as DestroyShaderRecord. The next record may lie at this address, and the fast draw would
    // take that shader for the one of the draw before.
    InvalidateFastDrawForRecordLocked(record);
    std::lock_guard shader_lock(record->host_mutex);
    ReleaseHostShader(record);  // banjo-nx (2026-10-28)
  }
  g_guest_shaders.erase(it);
  ForgetShader(shader_va);
}

// Port 1732 (2026-12-27): VertexDeclarationRecord::elements_id. Any thread.
[[gnu::cold]] static u32 DeclarationElementsId(const std::vector<GuestVertexElement> &elements) {
  static std::mutex mutex;
  static auto &ids = *new std::unordered_map<uint64_t, u32>;
  const uint64_t hash = XXH3_64bits(elements.data(), elements.size() * sizeof(GuestVertexElement));
  std::lock_guard lock(mutex);
  return ids.try_emplace(hash, u32(ids.size() + 1)).first->second;
}

void BuildDeclarationLayout(VertexDeclarationRecord &declaration) {
  declaration.layout =
      BuildHostVertexLayout(declaration.elements.data(), u32(declaration.elements.size()));
  // FNV-1a over what the input layout depends on.
  uint64_t hash = 0xCBF29CE484222325ull;
  auto mix = [&hash](uint64_t v) { hash = (hash ^ v) * 0x100000001B3ull; };
  for (const plume::RenderInputElement &e : declaration.layout.input_elements) {
    mix(e.location);
    mix(uint64_t(e.format));
    mix(e.slotIndex);
    mix(e.alignedByteOffset);
  }
  for (u32 s = 0; s < kMaxVertexStreams; ++s)
    mix(declaration.layout.streams[s].host_stride);
  declaration.layout_hash = hash;
  // banjo-nx (2026-10-23, batch 6): VertexDeclarationRecord::stream_order.
  u32 seen = 0;
  declaration.stream_count = 0;
  for (const GuestVertexElement &e : declaration.elements) {
    const u32 stream = u16(e.Stream);
    if (stream >= kMaxVertexStreams || (seen & (1u << stream)))
      continue;
    seen |= 1u << stream;
    declaration.stream_order[declaration.stream_count++] = u8(stream);
  }
  declaration.elements_id = DeclarationElementsId(declaration.elements);
}

// Port 624 (nier-nx, LoLrD/nier-nx 112a0aa8, 2026-12-07): a vertex declaration the game initialised in its own memory.
// NieR's engine fills declarations by calling the XDK's initializer directly (its 82570910, from four places), not
// through CreateVertexDeclaration, so Renut had no record of them and dropped the draws (a black scene with no models).
// Read from the guest object when a draw names a declaration the renderer does not know: Common's type 5, the elements as
// guest_declaration_rule.h counts them; one record per element list (by hash), each new list logged once. Hardened: the
// type checked, at most 64 elements, at most 4,096 lists (then none: the draw dropped as before).
// Port 1088 (Enslaved-NX and BAO-NX, 2026-12-26; reworked): here instead of in render/draw.cpp, as D3DVertexShader_Bind
// asks too, from the game's thread: a bind with such a declaration was dropped without a word, and the shader's draws had no
// vertex input. The peers read the object again and built its layout at every bind; here both ask one table (its lock is
// taken only when a thread's declaration differs from its last one). renut_guest_declaration_read = false: the draw and
// the bind dropped, as before.
REXCVAR_DEFINE_BOOL(renut_guest_declaration_read, true, "Renut",
                    "A draw or a D3DVertexShader_Bind whose vertex declaration Renut did not create (the game initialised "
                    "it in its own memory) reads it from the guest object instead of being dropped (nier-nx, Enslaved-NX, "
                    "BAO-NX). false: dropped, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1183 (mf2_nx, MasaGratoR, 2026-12-26): the declaration such a draw reads as it was when the draw was made (render/
// own_declaration_rule.h: why). Looked at only once a game has shown a declaration of its own (g_own_declarations_seen):
// other games pay one plain load a draw; the few draws queued before that read the object late, as before. At most
// kMaxOwnDeclarations lists (then the draw reads the object when it is drawn, as before).
REXCVAR_DEFINE_BOOL(renut_declaration_at_draw, true, "Renut",
                    "A draw with a vertex declaration of the game's own (renut_guest_declaration_read) uses its elements as "
                    "they were when the game made the draw, not as they are when the render thread gets to it: games that "
                    "reuse the memory drew with the next declaration (mf2_nx). false: read when drawn, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<bool> g_own_declarations_seen{false};  // resources.h
namespace {
constexpr u32 kMaxOwnDeclarations = 4096;
NumberedRecords<VertexDeclarationRecord, kMaxOwnDeclarations> g_own_declarations;
}  // namespace

const VertexDeclarationRecord *GuestDeclaration(u32 declaration_va) {
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09): NFSMW's declarations are the game's own objects (CreateVertexDeclaration 8259C470), which
  // its layer records by address (src/nfsmw_motor/shaders.cpp).
  return FindVertexDeclarationLocked(declaration_va);  // (State().mutex)
#else
  static const bool on = REXCVAR_GET(renut_guest_declaration_read);
  if (!on || !declaration_va)
    return nullptr;
  const auto *bytes = GuestPtr<const u8>(declaration_va);
  if (!bytes || (GuestDeclarationWord(bytes) & d3d::kCommonTypeMask) != u32(d3d::ResourceType::VertexDeclaration))
    return nullptr;
  const u32 count = GuestDeclarationElements(bytes);
  if (!count)
    return nullptr;
  static_assert(sizeof(GuestVertexElement) == kGuestDeclarationElementBytes);
  const auto *elements = reinterpret_cast<const GuestVertexElement *>(bytes + kGuestDeclarationElementsOffset);
  const uint64_t hash = XXH3_64bits(elements, count * sizeof(GuestVertexElement));
  thread_local uint64_t last_hash = 0;
  thread_local const VertexDeclarationRecord *last = nullptr;
  if (last && hash == last_hash)
    return last;
  constexpr size_t kMaxRecords = kMaxOwnDeclarations;
  static std::mutex mutex;
  static std::unordered_map<uint64_t, std::unique_ptr<VertexDeclarationRecord>> records;
  std::lock_guard lock(mutex);
  auto it = records.find(hash);
  if (it == records.end()) {
    if (records.size() >= kMaxRecords)
      return nullptr;
    auto record = std::make_unique<VertexDeclarationRecord>();
    record->self_va = declaration_va;  // for the logs: the first object seen with these elements
    record->elements.assign(elements, elements + count);
    BuildDeclarationLayout(*record);
    static uint32_t logged = 0;
    if (logged < 64) {
      ++logged;
      std::string text;
      for (const GuestVertexElement &e : record->elements)
        text += fmt::format(" s{}+{}:{:06X}:{}.{}", u32(e.Stream), u32(e.Offset), u32(e.Type), e.Usage, e.UsageIndex);
      RGPU_INFO("[declaration] the game's own declaration {:08X} ({:016X}): {} elements{}, count word {} "
                "(renut_guest_declaration_read)", declaration_va, hash, count, text,
                GuestDeclarationWord(bytes + kGuestDeclarationCountOffset));
    }
    record->own_number = g_own_declarations.Add(record.get());  // port 1183
    it = records.emplace(hash, std::move(record)).first;
    static const bool at_draw = REXCVAR_GET(renut_declaration_at_draw);
    if (at_draw) {
      g_own_declarations_seen.store(true, std::memory_order_relaxed);
      NoPlainDraws();  // port 1419: the draws' hooks look at it again
    }
  }
  last_hash = hash;
  last = it->second.get();
  return last;
#endif
}

u32 OwnDeclarationNow(u32 device_va) {
  const auto *word = GuestPtr<const be_u32>(device_va + d3d::kDeviceOffsetVertexDeclaration);
  const u32 va = device_va && word ? u32(*word) : 0;
  // None set, one inside the device (it is in the draw's snapshot), or one of Renut's records (never laid out again).
  if (!va || va - device_va < d3d::kDeviceSnapshotSize ||
      FindRecord<VertexDeclarationRecord>(va, RecordKind::VertexDeclaration))
    return 0;
  const VertexDeclarationRecord *own = GuestDeclaration(va);
  return own ? own->own_number : 0;
}

const VertexDeclarationRecord *OwnDeclaration(u32 number, u32 declaration_va) {
  if (const VertexDeclarationRecord *own = g_own_declarations.Find(number))
    return own;
  return GuestDeclaration(declaration_va);
}

const VertexDeclarationRecord *ShaderFetchDeclarationLocked(ShaderRecord &vs) {
  if (vs.fetch_declaration_built)
    return vs.fetch_declaration.get();
  vs.fetch_declaration_built = true;
  if (!vs.entry || !vs.entry->vertexInputCount)
    return nullptr;
  auto declaration = std::make_unique<VertexDeclarationRecord>();
  const ShaderVertexInput *inputs = g_activeShaderVertexInputs + vs.entry->vertexInputOffset;
  for (u32 i = 0; i < vs.entry->vertexInputCount; ++i) {
    const ShaderVertexInput &input = inputs[i];
    // Stream n's fetch constant is Xenos index 95 - n (d3d::StreamFetchIndex).
    const u32 first_stream_fetch = d3d::kFirstVertexFetchIndex;
    if (input.fetchIndex < first_stream_fetch || input.fetchIndex > 95)
      continue;
    const u32 stream = 95 - input.fetchIndex;
    const u32 type = FetchDeclType(input.format, input.flags & 1, input.flags & 2);
    if (type == kDeclTypeUnused)
      continue;
    GuestVertexElement element{};
    element.Stream = u16(stream);
    element.Offset = u16(input.offsetDwords * 4);
    element.Type = type;
    element.Method = 0;
    element.Usage = input.usage;
    element.UsageIndex = input.usageIndex;
    declaration->elements.push_back(element);
    if (stream < d3d::kMaxStreams && !vs.fetch_strides[stream])
      vs.fetch_strides[stream] = input.strideDwords * 4u;
  }
  if (declaration->elements.empty())
    return nullptr;
  BuildDeclarationLayout(*declaration);
  vs.fetch_declaration = std::move(declaration);
  return vs.fetch_declaration.get();
}

// S4ep2-XBLA-nx (github.com/FurryLilManChild/S4ep2-XBLA-nx, GPL-3.0, 0.5.0; its 850eb991 "Fix attempt: vertex shader
// inputs the device's declaration lacks come from the shader's own vfetch"): on the Xenos each vfetch carries its own
// stream, offset and format, so an input the device's declaration has no element for still reads memory; here it got
// the input layout's default. Its own run: no "[s4 inputs]" line ever (the draws' declarations all had the element the
// suspect lacked), so it never fired there: an accuracy option, off by default. Off: the device's declaration as before.
REXCVAR_DEFINE_BOOL(s4ep2_merge_shader_inputs, false, "Banjo/Renut",
                    "From S4ep2-XBLA-nx: a vertex shader input the device's declaration has no element for (same usage "
                    "and index) reads from the stream, offset and format the shader's own vfetch gives, as on the "
                    "console. false: the input layout's default for it, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

const VertexDeclarationRecord *DeclarationWithShaderInputsLocked(const VertexDeclarationRecord *declaration,
                                                                 ShaderRecord &vs) {
  if (!declaration || !vs.entry || !vs.entry->vertexInputCount)
    return declaration;
  struct Key {
    const void *decl;
    uint64_t decl_hash;
    const void *shader;
    uint64_t shader_hash;
    bool operator<(const Key &o) const {
      return std::tie(decl, decl_hash, shader, shader_hash) < std::tie(o.decl, o.decl_hash, o.shader, o.shader_hash);
    }
  };
  // null: nothing missing, the device's own. The records live for the run (the pointers the draws keep stay valid).
  static std::map<Key, std::unique_ptr<VertexDeclarationRecord>> merged;
  static uint64_t made = 0, logged = 0;
  const Key key{declaration, declaration->layout_hash, &vs, vs.hash};
  if (auto it = merged.find(key); it != merged.end())
    return it->second ? it->second.get() : declaration;
  const VertexDeclarationRecord *fetch = ShaderFetchDeclarationLocked(vs);
  std::unique_ptr<VertexDeclarationRecord> out;
  std::string added;
  if (fetch) {
    for (const GuestVertexElement &e : fetch->elements) {
      bool have = false;
      for (const GuestVertexElement &d : declaration->elements)
        have = have || (d.Usage == e.Usage && d.UsageIndex == e.UsageIndex);
      if (have)
        continue;
      if (!out) {
        out = std::make_unique<VertexDeclarationRecord>();
        out->x360 = declaration->x360;
        out->self_va = declaration->self_va;
        out->elements = declaration->elements;
      }
      out->elements.push_back(e);
      added += fmt::format(" {}.{} (stream {} +{}, type {:06X})", e.Usage, e.UsageIndex, u32(e.Stream), u32(e.Offset),
                           u32(e.Type));
    }
  }
  if (out) {
    BuildDeclarationLayout(*out);
    ++made;
    if (logged++ < 24)
      RGPU_INFO("[renut] declaration {:08X} + vertex shader {:016X}: added from the shader's vfetch:{} ({} so far; "
                "s4ep2_merge_shader_inputs)", declaration->self_va, vs.hash, added, made);
  }
  const VertexDeclarationRecord *result = out ? out.get() : declaration;
  merged.emplace(key, std::move(out));
  return result;
}

// GetHostShader's first call for a record (port 1406, 2026-12-27: apart from the answer every draw asks for).
[[gnu::cold, gnu::noinline]] static plume::RenderShader *MakeHostShader(ShaderRecord *shader) {
  std::lock_guard lock(shader->host_mutex);
  if (!shader->host) {
    // banjo-nx (2026-10-28, per-draw night): a live record's host of the same entry first (banjo_renut_shared_host_shaders),
    // then a destroyed one's (batch 6), then a new one.
    std::lock_guard live_lock(g_live_hosts_mutex);
    LiveHost &live = g_live_hosts[LiveHostKey(shader)];
    uint64_t *count = &g_hosts_shared;
    if (!live.shader) {
      live.shader = TakeKeptShader(shader->entry);  // banjo-nx (2026-10-23, batch 6)
      count = &g_hosts_kept;
      if (!live.shader) {
        live.shader = CreateCachedShader(Video::Device(), *shader->entry);
        count = &g_hosts_made;
      }
    }
    if (!live.shader) {
      g_live_hosts.erase(LiveHostKey(shader));
      RGPU_ERROR("Creating shader {:016X} failed", shader->hash);
      shader->entry = nullptr;  // don't retry every draw
      return nullptr;
    }
    ++live.records;
    shader->host = live.shader.get();
    if (!shader->pixel())  // port 1760: known from its first draw on, for the drawing thread too (JoinImmediateRun)
      __atomic_store_n(&shader->draw_summary.reads_vertex_id, int8_t(HostMayReadVertexId(shader->host)), __ATOMIC_RELAXED);
    ++*count;
    const uint64_t n = g_hosts_made + g_hosts_shared + g_hosts_kept;
    if (n >= 256 && (n & (n - 1)) == 0)
      RGPU_INFO("[renut] host shaders: {} made, {} shared with a live object of the same shader "
                "(banjo_renut_shared_host_shaders), {} from a destroyed one (banjo_renut_shader_reuse); {} live",
                g_hosts_made, g_hosts_shared, g_hosts_kept, g_live_hosts.size());
  }
  return shader->host;
}

plume::RenderShader *GetHostShader(ShaderRecord *shader) {
  if (!shader || !shader->entry)
    return nullptr;
  // Built already: draws call this under State().mutex, which destruction
  // (DestroyShaderRecord) takes too, and only this function sets 'host'.
  if (plume::RenderShader *host = shader->host) [[likely]]
    return host;
  return MakeHostShader(shader);
}

void DestroyVertexDeclarationRecord(VertexDeclarationRecord *declaration) {
  if (!declaration)
    return;
  std::lock_guard lock(State().mutex);
  InvalidateFastDrawForRecordLocked(declaration);  // banjo-nx (2026-10-28): it may hold this record
  ForgetVertexDeclarationLocked(declaration->self_va);
  __atomic_store_n(&declaration->look_mark, u64(0), __ATOMIC_RELAXED);  // port 1642: no look finds it from here on
  DestroyRecord(declaration);
}

void DestroyShaderRecord(ShaderRecord *shader) {
  if (!shader)
    return;
  // Pipelines built from it keep their own compiled copy; only the module goes.
  {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    InvalidateFastDrawForRecordLocked(shader);  // banjo-nx (2026-10-28): it may hold this record
    ForgetShader(shader->self_va);
    __atomic_store_n(&shader->look_mark, u64(0), __ATOMIC_RELAXED);  // port 1640: no look finds it from here on
    std::lock_guard shader_lock(shader->host_mutex);
    ReleaseHostShader(shader);  // banjo-nx (2026-10-23, batch 6; 2026-10-28: the registry's)
  }
  DestroyRecord(shader);
}

// halo3-nx (2026-11-03, banjo_renut_recorded_binds): a shader's binds, each kept once, by id (index + 1).
// ssasr-nx (2026-11-27, batch 5 H9): raised whenever a shader's last binding may have changed (NoteLastBindingFast),
// so the draw hook can keep the answer of LastBindingOf for the vertex shader of the draw before
// (backend/queued.cpp).
std::atomic<uint32_t> g_last_binding_gen{0};

namespace {
struct RecordedBinding {
  u32 shader_va = 0;
  std::shared_ptr<VertexDeclarationRecord> declaration;
  u32 strides[d3d::kMaxStreams] = {};
};
std::mutex g_bindings_mutex;
std::deque<RecordedBinding> g_bindings;
std::unordered_map<u32, std::vector<u32>> g_shader_bindings;
std::unordered_map<u32, u32> g_last_binding;

// blur-nx (2026-11-17, blur_renut_bindings_lockfree): g_last_binding as an open-addressed table (a shader's address in
// the high half of an entry, its last bind's id in the low half, one 64-bit word: never torn) and g_bindings' elements
// by id, both written under g_bindings_mutex (the map and the deque stay the truth) and read without it. Entries are
// only added or overwritten, never removed (the map is never erased), so a reader's probe ends at the shader's entry or
// at an empty one. Release stores, acquire loads: a bind's id seen in the table has its element in g_binding_ptrs.
// A full table (or an id past the pointer table) sends the readers back to the lock, as before.
// (port 1591: the table's place is known to the hooks, command_buffers.h)
}  // namespace
std::atomic<uint64_t> g_last_binding_fast[kLastBindingSlots];
namespace {
std::atomic<bool> g_last_binding_fast_full{false};
constexpr u32 kBindingPtrs = 1u << 16;
std::atomic<const RecordedBinding *> g_binding_ptrs[kBindingPtrs];

bool BindingsLockFree() {
  static std::atomic<int8_t> on{0};  // ssasr-nx (2026-11-27, loads batch L107)
  return LatchedSwitch(on, [] { return bool(REXCVAR_GET(blur_renut_bindings_lockfree)); });
}

// Under g_bindings_mutex.
void NoteLastBindingFast(u32 shader_va, u32 id) {
  if (g_last_binding_fast_full.load(std::memory_order_relaxed)) {
    g_last_binding_gen.fetch_add(1, std::memory_order_release), NoteDrawBindingsChanged();  // ssasr-nx (batch 5 H9): the map changed
    return;
  }
  const uint64_t entry = (uint64_t(shader_va) << 32) | id;
  for (u32 i = 0, slot = LastBindingSlot(shader_va); i < kLastBindingSlots; ++i, slot = (slot + 1) & (kLastBindingSlots - 1)) {
    const uint64_t e = g_last_binding_fast[slot].load(std::memory_order_relaxed);
    if (e == 0 || u32(e >> 32) == shader_va) {
      if (e != entry) {
        g_last_binding_fast[slot].store(entry, std::memory_order_release);
        g_last_binding_gen.fetch_add(1, std::memory_order_release), NoteDrawBindingsChanged();  // ssasr-nx (batch 5 H9)
      }
      return;
    }
  }
  g_last_binding_fast_full.store(true, std::memory_order_release);
  g_last_binding_gen.fetch_add(1, std::memory_order_release), NoteDrawBindingsChanged();  // ssasr-nx (batch 5 H9)
}

// Port 1640: the id a shader's own record keeps too; under g_bindings_mutex, before the tables' generation is raised for it.
void KeepLastBinding(u32 shader_va, u32 id) {
  if (auto *const record = FindRecord<ShaderRecord>(shader_va, RecordKind::VertexShader))
    __atomic_store_n(&record->last_binding, id, __ATOMIC_RELEASE);
}

u32 InternBinding(u32 shader_va, const VertexDeclarationRecord &declaration, const u32 (&strides)[d3d::kMaxStreams]) {
  std::lock_guard lock(g_bindings_mutex);
  std::vector<u32> &ids = g_shader_bindings[shader_va];
  for (const u32 id : ids) {
    const RecordedBinding &b = g_bindings[id - 1];
    if (std::memcmp(b.strides, strides, sizeof(strides)) == 0 &&
        b.declaration->elements.size() == declaration.elements.size() &&
        std::memcmp(b.declaration->elements.data(), declaration.elements.data(),
                    declaration.elements.size() * sizeof(GuestVertexElement)) == 0) {
      g_last_binding[shader_va] = id;
      KeepLastBinding(shader_va, id);
      NoteLastBindingFast(shader_va, id);  // blur-nx (2026-11-17)
      return id;
    }
  }
  RecordedBinding &b = g_bindings.emplace_back();
  b.shader_va = shader_va;
  b.declaration = std::make_shared<VertexDeclarationRecord>(declaration);
  std::memcpy(b.strides, strides, sizeof(strides));
  const u32 id = u32(g_bindings.size());
  if (id < kBindingPtrs)
    g_binding_ptrs[id].store(&b, std::memory_order_release);  // blur-nx (2026-11-17): before the id is published
  ids.push_back(id);
  g_last_binding[shader_va] = id;
  KeepLastBinding(shader_va, id);
  NoteLastBindingFast(shader_va, id);  // blur-nx (2026-11-17)
  static uint32_t rebinds = 0;
  if (ids.size() > 1 && (++rebinds <= 16 || rebinds % 1000 == 0))
    RGPU_INFO("Vertex shader {:08X} bound with layout {} of its own (declaration {:08X}, stride {}; {} such binds so far)",
              shader_va, ids.size(), declaration.self_va, strides[0], rebinds);
  return id;
}

// Port 1640: a shader made by the renderer, all of it filled in: its last bind is what the tables say of its address (they never
// forget one: an address used again keeps the older shader's until its own first bind), then the mark.
void ReadyShaderRecord(ShaderRecord *shader) {
  {
    std::lock_guard lock(g_bindings_mutex);
    const auto it = g_last_binding.find(shader->self_va);
    shader->last_binding = it != g_last_binding.end() ? it->second : 0;
    __atomic_store_n(&shader->look_mark, ShaderLookMark(shader->self_va, u32(shader->kind)), __ATOMIC_RELEASE);
  }
  StartRecordLook();
}
}  // namespace

[[gnu::noinline]] static u32 LastBindingOfImpl(u32 shader_va, int8_t known);
u32 LastBindingOf(u32 shader_va) { return LastBindingOfImpl(shader_va, -1); }
// Port 1406 (host code round, 2026-12-27): QueueDraw's way (both switches on, relaxed probes) on its own. In LastBindingOfImpl the
// probes' order is a run-time value, and GCC makes the strongest load of that: every probe was an ldar in spite of A/B 705.
// Here they are plain loads, followed by the one acquire fence where the caller asks for more than the id, as there; a
// full table or a switch off takes LastBindingOfImpl. The same entry is the answer.
[[gnu::always_inline]] inline uint64_t LoadProbe(const std::atomic<uint64_t> &slot) {
#if defined(__SWITCH__)
  return *reinterpret_cast<const volatile uint64_t *>(&slot);  // (a relaxed load, in one instruction)
#else
  return slot.load(std::memory_order_relaxed);
#endif
}
static u32 LastBindingInTable(u32 shader_va, bool relaxed, int8_t known, bool id_only);
u32 LastBindingOfProbes(u32 shader_va, bool relaxed, int8_t known, bool id_only) {
  if (known == 3) [[likely]] {  // port 1640: the id beside the mark of the shader's record, on the line the draw reads next
    if (const ShaderRecord *const record = ShaderRecordAt(shader_va, RecordKind::VertexShader)) [[likely]] {
      state_census::Add(state_census::kBindRecord);
      const u32 id = *const_cast<const volatile u32 *>(&record->last_binding);
      if (!id_only)
        std::atomic_thread_fence(std::memory_order_acquire);
      return id;
    }
  }
  return LastBindingInTable(shader_va, relaxed, known, id_only);
}
[[gnu::noinline]] static u32 LastBindingInTable(u32 shader_va, bool relaxed, int8_t known, bool id_only) {
  if (!relaxed || known != 3 || !shader_va || g_last_binding_fast_full.load(std::memory_order_relaxed)) [[unlikely]]
    return LastBindingOfImpl(shader_va, known);
  state_census::Add(state_census::kBindTable);
  for (u32 i = 0, slot = LastBindingSlot(shader_va); i < kLastBindingSlots; ++i, slot = (slot + 1) & (kLastBindingSlots - 1)) {
    const uint64_t e = LoadProbe(g_last_binding_fast[slot]);
    if (u32(e >> 32) == shader_va || !e) {
      if (!id_only)
        std::atomic_thread_fence(std::memory_order_acquire);
      if (g_look_check) [[unlikely]]
        CheckLastBinding(shader_va, u32(e));
      return u32(e);
    }
  }
  return LastBindingOfImpl(shader_va, known);
}
bool RecordedBindsOnLatched() {
  static std::atomic<int8_t> on_latched{0};  // ssasr-nx (loads batch L107): its guard was 4 samples in loadsA
  return LatchedSwitch(on_latched, [] { return bool(REXCVAR_GET(banjo_renut_recorded_binds)); });
}
int8_t BindingSwitchesNow() { return int8_t((RecordedBindsOnLatched() ? 1 : 0) | (BindingsLockFree() ? 2 : 0)); }
// Port 1406: the general way, for a caller that did not read the switches ('known' -1), a switch off or a full table. Its probes
// are acquire loads whoever asks (as strong as what each caller wanted of them), so it needs neither 'relaxed' nor 'id_only'.
static u32 LastBindingOfImpl(u32 shader_va, int8_t known) {
  // renut-ultimate (2026-12-18, A/B 724): the two switches as the caller read them once a frame ('known'), else here.
  const bool on = known >= 0 ? (known & 1) != 0 : RecordedBindsOnLatched();
  if (!on || !shader_va)
    return 0;
  // blur-nx (2026-11-17, blur_renut_bindings_lockfree): the table's answer, the map's as of the read.
  if ((known >= 0 ? (known & 2) != 0 : BindingsLockFree()) && !g_last_binding_fast_full.load(std::memory_order_acquire)) {
    for (u32 i = 0, slot = LastBindingSlot(shader_va); i < kLastBindingSlots;
         ++i, slot = (slot + 1) & (kLastBindingSlots - 1)) {
      const uint64_t e = g_last_binding_fast[slot].load(std::memory_order_acquire);
      if (u32(e >> 32) == shader_va || !e)
        return u32(e);  // (an empty entry: 0, no bind)
    }
  }
  std::lock_guard lock(g_bindings_mutex);
  const auto it = g_last_binding.find(shader_va);
  return it != g_last_binding.end() ? it->second : 0;
}

void ApplyBindingLocked(u32 id) {
  const RecordedBinding *b = nullptr;
  if (BindingsLockFree() && id < kBindingPtrs)  // blur-nx (2026-11-17): stored before the id was handed out
    b = g_binding_ptrs[id].load(std::memory_order_acquire);
  if (!b) {
    std::lock_guard lock(g_bindings_mutex);
    b = &g_bindings[id - 1];  // (a deque: its elements stay where they are)
  }
  auto *shader = FindShaderLocked(b->shader_va, RecordKind::VertexShader);
  if (!shader || shader->applied_binding == id)
    return;
  // banjo-nx (2026-10-27, render thread night): the fast path and its stream memo may hold the declaration this replaces
  // and read these strides: dropped (a bind after the first draws; N&B binds at creation).
  InvalidateFastDrawForRecordLocked(shader);
  shader->bound_declaration = b->declaration;
  for (const GuestVertexElement &element : b->declaration->elements) {
    const u32 stream = element.Stream;
    if (stream < d3d::kMaxStreams)
      shader->bound_strides[stream] = b->strides[stream];
  }
  shader->applied_binding = id;
}

} // namespace renut::gpu

namespace {

// kameo-nx (2026-11-03, banjo_renut_fetch3d_on_2d): the slots the microcode reads through tfetch3D. The fetch constant says
// what the data is, the instruction which table the recompiled shader reads, and they can differ. Field positions are
// XenosRecomp's shader_code.h; the walk over the control flow is that of Kameo: RePowered's ScanShaderConstantRange
// (src/gpu/shaders/ucode_scan.cpp, MaxDeadBear and BiRabittoh, MIT).
u32 Fetch3DMask(const u8 *container) {
  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  const u32 virtual_size = header->virtualSize;
  const u32 physical_size = header->physicalSize;
  // A version 0x0E container (XenosRecomp's container_0e.h) has the microcode as its whole physical part; 0x11 names where
  // it starts.
  u32 physical_offset = 0;
  if ((u32(header->flags) & 0xFFFFFF00u) != 0x102A0E00u) {
    const u32 shader_offset = header->shaderOffset;
    if (shader_offset + 4 > virtual_size)
      return 0;
    physical_offset = *reinterpret_cast<const be_u32 *>(container + shader_offset);
  }
  if (physical_offset >= physical_size)
    return 0;
  const auto *code = reinterpret_cast<const be_u32 *>(container + virtual_size + physical_offset);
  const u32 dwords = (physical_size - physical_offset) / 4;
  u32 mask = 0;
  u32 control_flow_end = dwords;  // the instructions start at the lowest address an exec names
  for (u32 at = 0; at + 3 <= control_flow_end; at += 3) {
    const u32 c0 = code[at], c1 = code[at + 1], c2 = code[at + 2];
    const u32 pair[2][2] = {{c0, c1 & 0xFFFF}, {(c1 >> 16) | (c2 << 16), c2 >> 16}};
    for (const auto &cf : pair) {
      const u32 opcode = (cf[1] >> 12) & 0xF;
      if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14))
        continue;
      const u32 address = cf[0] & 0xFFF;
      if (!address)
        continue;
      control_flow_end = std::min(control_flow_end, address * 3);
      const u32 count = (cf[0] >> 12) & 7;
      u32 sequence = (cf[0] >> 16) & 0xFFF;
      for (u32 i = 0; i < count; ++i, sequence >>= 2) {
        const u32 instruction = (address + i) * 3;
        if (instruction + 3 > dwords)
          return mask;
        if (!(sequence & 1))
          continue;
        const u32 w0 = code[instruction], w2 = code[instruction + 2];
        if ((w0 & 0x1F) == 1 && ((w2 >> 14) & 3) == 2)  // TextureFetch, TextureDimension::Texture3D
          mask |= 1u << ((w0 >> 20) & 31);
      }
    }
  }
  return mask;
}

// vivapinata-nx (2026-11-03, the white bird): the export mode in a vertex shader's header (XenosRecomp's Shader::field8, the word the
// console's Direct3D puts in SQ_PROGRAM_CNTL: the emulated GPU saw 0x17010009 for a header's 0x07010009). 7 is multipass.
// renut-ultimate: a 0x11 container only (a 0x0E one's header is laid out otherwise: no export mode read there).
bool ContainerIsExportOnly(const uint8_t *container) {
  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  // culdcept-nx: version 0x10 too (XDK 2.0.3424: the same shader info as 0x11).
  if ((u32(header->flags) & 0xFFFFFF00u) != 0x102A1100u && (u32(header->flags) & 0xFFFFFF00u) != 0x102A1000u)
    return false;
  const u32 word_offset = u32(header->shaderOffset) + 8;
  if (word_offset + 4 > u32(header->virtualSize))
    return false;
  return ((u32(*reinterpret_cast<const be_u32 *>(container + word_offset)) >> 24) & 7) == 7;
}

#if !defined(NFSMW_MOTOR_BASE)  // nfsmw-nx (2026-12-09): records with Katamari's 24-byte header
u32 CreateShaderRecord(const be_u32 *function, bool pixel) {
  if (!function)
    return 0;
  const auto *container = reinterpret_cast<const uint8_t *>(function);
  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  // kameo-nx (2026-11-02, from feedingfrenzy-nx): version 0x0E too (XDK 2135 and 2571); the translator reads it through
  // XenosRecomp/container_0e.h, and only the sizes are read here.
  // culdcept-nx (2026-11-19): version 0x10 too (XDK 2.0.3424's run-time compiler; XenosRecomp/container_10.h).
  if ((u32(header->flags) & 0xFFFFFF00u) != 0x102A1100u && (u32(header->flags) & 0xFFFFFF00u) != 0x102A0E00u &&
      (u32(header->flags) & 0xFFFFFF00u) != 0x102A1000u) {
    RGPU_ERROR("Create{}Shader: not a shader container (flags {:08X})", pixel ? "Pixel" : "Vertex",
               u32(header->flags));
    return 0;
  }

  auto *shader = CreateRecord<ShaderRecord>(pixel ? RecordKind::PixelShader
                                                  : RecordKind::VertexShader);
  if (!shader)
    return 0;
  const auto type = pixel ? d3d::ResourceType::PixelShader : d3d::ResourceType::VertexShader;
  shader->x360.resource.Common = kCommonD3DCreated | u32(type);
  shader->x360.resource.ReferenceCount = 1u;

  shader->hash = HashShaderContainer(container);
  // Port 196 (TFU-nx's): kept for GetFunction (below), with banjo_renut_shader_get_function.
  static std::atomic<int8_t> keep_container_slot{0};  // port 1178
  const bool keep_container =
      ::rex::LatchedFlag(keep_container_slot, [] { return bool(REXCVAR_GET(banjo_renut_shader_get_function)); });
  if (keep_container)
    shader->container.assign(container, container + u32(header->virtualSize) + u32(header->physicalSize));
  shader->entry = FindShaderEntry(shader->hash);
  shader->fetch_3d_mask = Fetch3DMask(container);  // kameo-nx (2026-11-03)
  shader->export_only = !pixel && ContainerIsExportOnly(container);  // vivapinata-nx (2026-11-03)
  shader->fetch_filters = ScanFetchFilters(container);  // port 145 (tw2de_nx's, 2026-10-31)
  if (!pixel && CoverProofWanted())  // port 1175
    shader->position = ScanPositionProgram(container);
  if (CopyScanWanted())  // port 1181 (1533)
    ScanRestoreShader(container, pixel, shader->texcoord0, shader->copies_fetch);
  if (pixel && (UnseenPassesWanted() || UnreadTexturesWanted())) {  // ports 1538 and 1549
    shader->unseen = ScanUnseenShader(container);
    shader->unread_ask = shader->unseen && shader->unseen->kind == PixelProgram::Kind::kMix;
    NoteUnseenShader(shader->unseen.get());
  }
  shader->straight = StraightShaderWanted(container);  // ports 1547 and 1978
  if (!shader->entry)
    CaptureMissingShader(container, pixel, shader->hash);
  NoteShaderSortKey(shader->self_va, shader->hash, ShaderSortableByHash(shader->hash, shader->entry, pixel));  // 2026-10-27
  PipelineShaderLoaded(shader->entry);
  ReadyShaderRecord(shader);  // port 1640
  // Draws before it may have found no shader at the address (FindShaderLocked).
  render_thread::Queue([va = shader->self_va] { ForgetShader(va); });
  return shader->self_va;
}

#endif  // NFSMW_MOTOR_BASE

// nfsmw-nx (2026-12-09, docs/motor-base-plan.md): RegisterGuestShader's steps once the container (virtual part, then
// physical part) is at hand: NFSMW's layer has it in one piece where the game creates the shader.
void RegisterShaderContainer(u32 shader_va, const uint8_t *container, bool pixel) {
  const RecordKind kind = pixel ? RecordKind::PixelShader : RecordKind::VertexShader;
  const uint64_t hash = HashShaderContainer(container);
  const bool export_only = !pixel && ContainerIsExportOnly(container);  // vivapinata-nx (2026-11-03)
  // Captured here, where its container is at hand, only when the cache lacks it.
  const ShaderCacheEntry *const sort_entry = FindShaderEntry(hash);
  if (!sort_entry)
    CaptureMissingShader(container, pixel, hash);
  NoteShaderSortKey(shader_va, hash, ShaderSortableByHash(hash, sort_entry, pixel));  // banjo-nx (2026-10-27)

  // In order with the draws that use it (render thread).
  const FetchFilterOverrides fetch_filters = ScanFetchFilters(container);  // port 145 (tw2de_nx's)
  std::shared_ptr<const PositionProgram> position =  // port 1175
      !pixel && CoverProofWanted() ? ScanPositionProgram(container) : nullptr;
  std::shared_ptr<const PositionProgram> texcoord0;  // port 1181
  int8_t copies_fetch = -1;
  if (CopyScanWanted())
    ScanRestoreShader(container, pixel, texcoord0, copies_fetch);
  std::shared_ptr<const PixelProgram> unseen =  // ports 1538 and 1549
      pixel && (UnseenPassesWanted() || UnreadTexturesWanted()) ? ScanUnseenShader(container) : nullptr;
  NoteUnseenShader(unseen.get());
  std::shared_ptr<const StraightShader> straight = StraightShaderWanted(container);  // ports 1547 and 1978
  render_thread::Queue([shader_va, pixel, hash, kind, fetch_3d_mask = Fetch3DMask(container), export_only,
                        fetch_filters, position, texcoord0, copies_fetch, unseen, straight] {
    auto &shader = g_guest_shaders[shader_va];
    if (shader && shader->hash == hash && shader->kind == kind)
      return;
    // A different shader in the same memory: pipelines keep their own compiled
    // copy of the old one, so its module can go now. Draws before it may also
    // have found none there (FindShaderLocked).
    ForgetShader(shader_va);
    if (shader) {  // banjo-nx (2026-10-23, batch 6): the old one's host shader kept
      InvalidateFastDrawForRecordLocked(shader.get());  // port 1603: as in ReleaseGuestShaderLocked
      std::lock_guard shader_lock(shader->host_mutex);
      ReleaseHostShader(shader.get());  // banjo-nx (2026-10-28)
    }
    shader = std::make_unique<ShaderRecord>();
    shader->kind = kind;
    shader->self_va = shader_va;
    shader->hash = hash;
    shader->entry = FindShaderEntry(hash);
    shader->fetch_3d_mask = fetch_3d_mask;  // kameo-nx (2026-11-03)
    shader->export_only = export_only;  // vivapinata-nx (2026-11-03)
    shader->fetch_filters = fetch_filters;  // port 145
    shader->position = position;            // port 1175
    shader->texcoord0 = texcoord0;          // port 1181
    shader->copies_fetch = copies_fetch;
    shader->unseen = unseen;  // port 1538
    shader->unread_ask = unseen && unseen->kind == PixelProgram::Kind::kMix;  // port 1549
    shader->straight = straight;  // port 1547
    PipelineShaderLoaded(shader->entry);
  });
  NoteInPlaceShader(shader_va, kind, sort_entry);  // blur-nx (2026-11-13, #13's fix): after the item above is queued
}

// The host side of a shader object the guest set up in place: its container is
// the virtual part inside the object followed by the physical part.
void RegisterGuestShader(u32 shader_va, u32 physical_va, bool pixel) {
  const u32 container_va = shader_va + (pixel ? kPixelShaderContainer : kVertexShaderContainer);
  const auto *header = GuestPtr<const d3d::ShaderContainer>(container_va);
  const u8 *physical = physical_va < 0x20000000u ? GuestPhysicalPtr<const u8>(physical_va)
                                                 : GuestPtr<const u8>(physical_va);
  if (!header || !physical)
    return;
  const u32 flags = header->flags;
  const u32 virtual_size = header->virtualSize;
  const u32 physical_size = header->physicalSize;
  if (((flags & 0xFFFFFF00u) != 0x102A1100u && (flags & 0xFFFFFF00u) != 0x102A0E00u &&
       (flags & 0xFFFFFF00u) != 0x102A1000u) || ((flags & 1) != 0) == pixel ||  // kameo-nx; culdcept-nx: 0x10
      virtual_size < sizeof(d3d::ShaderContainer) || virtual_size > 0x10000 ||
      physical_size == 0 || physical_size > 0x100000) {
    RGPU_ERROR("XGRegister{}Shader {:08X}: no shader container at {:08X} (flags {:08X})",
               pixel ? "Pixel" : "Vertex", shader_va, container_va, flags);
    return;
  }
  std::vector<uint8_t> container(size_t(virtual_size) + physical_size);
  std::memcpy(container.data(), header, virtual_size);
  std::memcpy(container.data() + virtual_size, physical, physical_size);
  RegisterShaderContainer(shader_va, container.data(), pixel);  // nfsmw-nx (2026-12-09): split, the same steps
}

// void XGRegisterVertexShader(D3DVertexShader *pShader, void *pPhysicalPart) [0x826376C8]
// As the original: the header (a vertex shader of one reference), and for
// each of its bind slots (two when the container's flag 0x20 is set) the
// vertex fetch instructions copied from the microcode into the slot.
void XGRegisterVertexShader_hook(u32 shader, u32 physical) {
  auto *bytes = GuestPtr<u8>(shader);
  if (!bytes)
    return;
  auto word = [bytes](u32 offset) -> be_u32 & {
    return *reinterpret_cast<be_u32 *>(bytes + offset);
  };
  std::memset(bytes, 0, kVertexShaderContainer);
  word(kVertexShaderPhysical) = physical;
  word(0x00) = 6u;            // Common: D3DRTYPE_VERTEXSHADER
  word(0x04) = 1u;            // ReferenceCount
  word(0x14) = 0xFFFF0000u;   // BaseFlush
  const u32 slots = (u32(word(kVertexShaderContainer)) & 0x20) ? 2 : 1;
  for (u32 slot = 0; slot < slots; ++slot) {
    const u32 bind = 0x28 + slot * 0x1A0;
    const u32 table = u32(word(0x380 + slot * 8));
    const u32 fetches = u32(word(table + 0x384));
    const u32 microcode = u32(word(kVertexShaderPhysical)) + u32(word(table + 0x368));
    const u32 list = table + 0x368 + (u32(word(table + 0x380)) + 9) * 4;
    for (u32 i = 0; i < fetches; ++i) {
      const u32 source = (u32(word(list + i * 4)) & 0xFFF) * 12 + microcode;
      const u32 destination = shader + bind + 0x1C + i * 12;
      if (destination != source) {
        u8 *to = GuestPtr<u8>(destination);
        const u8 *from = GuestPtr<const u8>(source);
        if (to && from)
          std::memmove(to, from, 12);
      }
    }
    word(bind) = 0xFFFFFFFFu;
  }
  RegisterGuestShader(shader, physical, false);
}

// void XGRegisterPixelShader(D3DPixelShader *pShader, void *pPhysicalPart) [0x826375A0]
void XGRegisterPixelShader_hook(u32 shader, u32 physical) {
  auto *bytes = GuestPtr<u8>(shader);
  if (!bytes)
    return;
  auto *words = reinterpret_cast<be_u32 *>(bytes);
  std::memset(bytes, 0, kPixelShaderContainer);
  words[0] = 7u;            // Common: D3DRTYPE_PIXELSHADER
  words[1] = 1u;            // ReferenceCount
  words[5] = 0xFFFF0000u;   // BaseFlush
  words[6] = physical;      // the physical part (+0x18)
  RegisterGuestShader(shader, physical, true);
}

// D3DVertexShader *D3DDevice_CreateVertexShader(const DWORD *pFunction) [0x826377C0]
#if !defined(NFSMW_MOTOR_BASE)  // nfsmw-nx (2026-12-09): Katamari's creations (NFSMW's game makes its own)
u32 D3DDevice_CreateVertexShader_hook(mapped_u32 function) {
  return CreateShaderRecord(static_cast<const be_u32 *>(function), false);
}

// D3DPixelShader *D3DDevice_CreatePixelShader(const DWORD *pFunction) [0x826375D8]
u32 D3DDevice_CreatePixelShader_hook(mapped_u32 function) {
  return CreateShaderRecord(static_cast<const be_u32 *>(function), true);
}

// D3DVertexDeclaration *D3DDevice_CreateVertexDeclaration(
//     const D3DVERTEXELEMENT9 *pVertexElements) [0x826379A0]
u32 D3DDevice_CreateVertexDeclaration_hook(rex::MappedPtr<GuestVertexElement> elements) {
  if (!elements)
    return 0;
  auto *declaration = CreateRecord<VertexDeclarationRecord>(RecordKind::VertexDeclaration);
  if (!declaration)
    return 0;
  declaration->x360.resource.Common =
      kCommonD3DCreated | u32(d3d::ResourceType::VertexDeclaration);
  declaration->x360.resource.ReferenceCount = REXCVAR_GET(renut_declaration_kept_reference) ? 2u : 1u;

  const GuestVertexElement *element = elements;
  // Port 1088 (burnout-nx, 2026-12-26): stream 255 ends the list too, the only test the first XDKs' own code makes.
  for (u32 i = 0; i < 64 && !GuestElementEnds(element[i].Stream, element[i].Type); ++i)
    declaration->elements.push_back(element[i]);
  BuildDeclarationLayout(*declaration);
  // Port 415 (renut_declaration_guest_fields): the original's guest-visible fields (VertexDeclarationRecord::guest_count).
  static std::atomic<int8_t> guest_fields_slot{0};  // port 1178
  const bool guest_fields =
      ::rex::LatchedFlag(guest_fields_slot, [] { return bool(REXCVAR_GET(renut_declaration_guest_fields)); });
  if (guest_fields) {
    const u32 count = u32(declaration->elements.size());  // at most 64 (the loop above)
    u32 max_stream = 0;
    std::memset(declaration->guest_streams, 0, sizeof(declaration->guest_streams));
    for (u32 i = 0; i < count; ++i) {
      const u32 stream = declaration->elements[i].Stream;
      max_stream = std::max(max_stream, stream);
      if (stream < 16)
        declaration->guest_streams[stream] = 0xFF;
      declaration->guest_elements[i] = declaration->elements[i];
    }
    declaration->guest_count = count;
    declaration->guest_max_stream = max_stream;
    declaration->guest_48 = 0u;
  }
  __atomic_store_n(&declaration->look_mark, ShaderLookMark(declaration->self_va, u32(RecordKind::VertexDeclaration)),
                   __ATOMIC_RELEASE);  // port 1642: all of it is there
  StartRecordLook();
  return declaration->self_va;
}
#endif  // NFSMW_MOTOR_BASE

// void D3DVertexShader_Bind(D3DVertexShader *pShader, D3DVertexDeclaration *pDecl,
//     const DWORD *pStreamStrides) [0x82628580] (TU3's build dropped the unused
// Flags and Index of the first release's)
// Patches a CVertexShader's vertex fetches to a declaration and the strides of
// streams 0..(highest stream in the declaration). Draws take their input layout
// from a declaration record instead, so nothing is patched; the declaration and
// strides are kept for draws that rely on the bind: N&B binds its shaders when
// it creates them and then draws with no declaration set, or with a zero
// SetStreamSource stride.
void D3DVertexShader_Bind_hook(u32 shader_va, u32 declaration_va, mapped_u32 stream_strides) {
  // The declaration and strides as they are now; the shader record is the
  // render thread's (draws read it), so it is updated there, in order.
  const VertexDeclarationRecord *declaration =
      FindRecord<VertexDeclarationRecord>(declaration_va, RecordKind::VertexDeclaration);
  if (!declaration) [[unlikely]]
    declaration = GuestDeclaration(declaration_va);  // port 1088: one the game laid out itself
  if (!declaration)
    return;
  u32 strides[d3d::kMaxStreams] = {};
  if (stream_strides) {
    const auto *guest_strides = static_cast<const be_u32 *>(stream_strides);
    for (const GuestVertexElement &element : declaration->elements) {
      const u32 stream = element.Stream;
      if (stream < d3d::kMaxStreams)
        strides[stream] = u32(guest_strides[stream]);
    }
  }
  const u32 binding = InternBinding(shader_va, *declaration, strides);
  render_thread::Queue([binding] { ApplyBindingLocked(binding); });
}

// Port 173 (from rehatched-nx, its commit 9d93d896): D3DVertexShader_Bind in the first release's form, (pShader, Flags,
// pDecl, pStreamStrides, Index), at XDK 2.0.9407 and 11164 (rehatched-nx's sub_82280DE8 reads the declaration's highest
// stream at r5 + 28 and the strides from r6). Unhooked, the game's own Bind read a declaration record of
// CreateVertexDeclaration's hook as its own and ran off the stack. Not bound here (Katamari's XDK has the three-argument
// form above); a port at such an XDK binds it at its address in place of D3DVertexShader_Bind_hook:
//   BANJO_RENUT_HOOK(sub_<its address>, D3DVertexShader_Bind_flags_hook);
[[maybe_unused]] void D3DVertexShader_Bind_flags_hook(u32 shader_va, u32 /*flags*/, u32 declaration_va,
                                                      mapped_u32 stream_strides, u32 /*index*/) {
  D3DVertexShader_Bind_hook(shader_va, declaration_va, stream_strides);
}

// Port 196 (TFU-nx's of 2026-11-11, via S4ep1-nx): void D3D{Vertex,Pixel}Shader_GetFunction(shader, void *pData,
// UINT *pSizeOfData). The Force Unleashed reads shader microcode back right after creating it. The originals read the
// guest object's layout (the container copy at +0x368 / +0x28, the physical part's pointer at +0x20 / +0x18), which a
// Renut record does not have: TFU's first Renut boot's memcpy ran 3.7 GB off the end of .data. With pData null the size
// goes to *pSizeOfData; otherwise the container is copied to pData. Not bound here (Katamari does not link them); a port
// whose game calls them binds both at their addresses with banjo_renut_shader_get_function on:
//   BANJO_RENUT_HOOK(sub_<its address>, D3DVertexShader_GetFunction_hook);
// A shader object the game laid out itself (XGRegister*Shader) has no record: then RenutShaderGetFunction returns false
// and the port calls the original it imports (TFU-nx's GuestVertexShaderGetFunction).
[[maybe_unused]] bool RenutShaderGetFunction(u32 shader_va, u32 data, u32 size_out, bool pixel) {
  auto *record = FindRecord<ShaderRecord>(shader_va, pixel ? RecordKind::PixelShader : RecordKind::VertexShader);
  if (!record || record->container.empty())
    return false;
  const u32 size = u32(record->container.size());
  if (!data) {
    if (auto *out = GuestPtr<be_u32>(size_out))
      *out = size;
    return true;
  }
  if (u8 *to = GuestPtr<u8>(data))
    std::memcpy(to, record->container.data(), size);
  return true;
}
[[maybe_unused]] void D3DVertexShader_GetFunction_hook(u32 shader, u32 data, u32 size_out) {
  RenutShaderGetFunction(shader, data, size_out, false);
}
[[maybe_unused]] void D3DPixelShader_GetFunction_hook(u32 shader, u32 data, u32 size_out) {
  RenutShaderGetFunction(shader, data, size_out, true);
}

// Port 173 (from rehatched-nx, its commit 4b3295a9: Angry Birds' crash at the end of level 1): void
// D3DVertexDeclaration_GetDeclaration(D3DVertexDeclaration*, D3DVERTEXELEMENT9 *pElements, UINT *pNumElements). The XDK's
// copies min(count, *pNumElements) elements from the declaration (its count at +24, its elements at +52), adds
// D3DDECL_END when there is room and stores count + 1. Renut's declarations are records whose guest block holds no
// elements: unhooked, a game that asks for a declaration's elements (Angry Birds' mesh code) got an array of zeros with
// no end marker, and its search for a usage ran off the stack. This answers from the record as the XDK does, with
// D3DDECL_END built here (Stream 0xFF, Type D3DDECLTYPE_UNUSED). Not bound here (Katamari does not call it); a port whose
// game does binds it at its address:
//   BANJO_RENUT_HOOK(sub_<its address>, D3DVertexDeclaration_GetDeclaration_hook);
[[maybe_unused]] void D3DVertexDeclaration_GetDeclaration_hook(u32 declaration_va, u32 elements_va, u32 count_va) {
  auto *count_word = GuestPtr<be_u32>(count_va);
  const auto *declaration = FindRecord<VertexDeclarationRecord>(declaration_va, RecordKind::VertexDeclaration);
  if (!count_word || !declaration)
    return;
  const u32 have = u32(declaration->elements.size());
  const u32 room = u32(*count_word);
  *count_word = have + 1;
  auto *out = elements_va ? GuestPtr<GuestVertexElement>(elements_va) : nullptr;
  if (!out)
    return;
  const u32 copied = std::min(have, room);
  for (u32 i = 0; i < copied; ++i)
    out[i] = declaration->elements[i];
  if (room > have) {
    GuestVertexElement end{};
    end.Stream = u16(0xFF);
    end.Offset = u16(0);
    end.Type = kDeclTypeUnused;
    out[have] = end;
  }
}

} // namespace

namespace renut::gpu {
// nfsmw-nx (2026-12-09): guest/resources.h.
void RegisterGuestShaderContainer(u32 shader_va, const uint8_t *container, bool pixel) {
  RegisterShaderContainer(shader_va, container, pixel);
}
}  // namespace renut::gpu

#if !defined(NFSMW_MOTOR_BASE)
BANJO_RENUT_HOOK(sub_824D6120, D3DDevice_CreateVertexShader_hook);  // D3DDevice_CreateVertexShader  // katamari-nx: N&B sub_826377C0, signature 0.85 (next 0.55)
BANJO_RENUT_HOOK(sub_824D6010, D3DDevice_CreatePixelShader_hook);  // D3DDevice_CreatePixelShader  // katamari-nx: N&B sub_826375D8, D3DDevice_CreatePixelShader: CreateVertexShader takes sub_824D6120 (0.85); this one's next best, 0.66
BANJO_RENUT_HOOK(sub_824D4C50, D3DDevice_CreateVertexDeclaration_hook);  // D3DDevice_CreateVertexDeclaration  // katamari-nx: N&B sub_826379A0, signature 0.77 (next 0.47)
#endif  // NFSMW_MOTOR_BASE
BANJO_RENUT_UNHOOKED_HOOK(sub_8263FBD0, D3DVertexShader_Bind_hook);  // D3DVertexShader_Bind  // katamari-nx: not hooked (D3DVertexShader_Bind: no clear counterpart (sig 0.35/0.28))
BANJO_RENUT_HOOK(sub_824D4838, XGRegisterVertexShader_hook);  // XGRegisterVertexShader  // katamari-nx: N&B sub_826376C8, signature 0.91 (next 0.32)
BANJO_RENUT_UNHOOKED_HOOK(sub_826375A0, XGRegisterPixelShader_hook);  // XGRegisterPixelShader  // katamari-nx: not hooked (XGRegisterPixelShader: no counterpart (sig 0.26))
