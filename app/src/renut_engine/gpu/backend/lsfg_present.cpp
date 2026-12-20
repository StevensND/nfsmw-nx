// pgr4-nx (2026-12-11, "this will be another option in the
// user menu through button combination"): blacklight_reswitch's lsfg_present.cpp (lemasterxar5, GPL-3.0), its
// keys named renut_lsfg_*, its files under the port's folder, lsfg (the base). Its own notes follow.
// prototype-nx (2026-12-05): frame generation at Renut's present, over lsfg-deko3d (thirdparty/lsfg-deko3d,
// GPL-3.0-or-later) with the user's own shader cache prepared by the web installer (sdmc:/config/lsfg/Cache/Deko3D/..., shared by
// every port and emulator: port 732; the port's own lsfg/Cache as the fallback).
// The generator follows colosia-nx's FrameGen (refs/colosia-nx/.../deko3d/lsfg.cpp, after Cemu-nx 1.3.3's
// DKFrameGenerator): the history and generated images are its own RGBA8 images; the real picture is blitted from the
// swap image into the history image of the phase, the chain's dispatches run, and each generated frame is blitted into
// a swap image of its own and presented before the real one. Everything here is a queue operation of the thread that
// owns the queue at the present (the command stage after its submit, or the render thread): no other thread uses it.
#include "renut_engine/gpu/backend/lsfg_present.h"
#include "renut_engine/gpu/backend/lsfg_order.h"  // LSFG GPU round (2026-12-17): the chain's dispatches in waves
#include "renut_engine/gpu/banjo_renut_tuning.h"

#include <plume_deko3d.h>
#include <deko3d.h>
#include <lsfg/backend/binding.hpp>
#include <lsfg/backend/cache_load.hpp>
#include <lsfg/backend/layout.hpp>
#include <lsfg/backend/schedule.hpp>
#include <lsfg/common/cache_format.hpp>
#include <lsfg/common/cache_store.hpp>
#include <lsfg/common/dksh.hpp>
#include <lsfg/common/error.hpp>
#include <lsfg/common/image_graph.hpp>
#include <lsfg/common/shader_set.hpp>  // the passes' names (renut_lsfg_profile_passes)
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>  // the base: GetExecutableFolder
#include <rex/logging.h>
#include <switch.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// The user (2026-12-05): one mode only, the frame rate doubled with the real frames held at 30: one generated frame per
// real one, each shown for one refresh, so a real frame takes two refreshes at least (30 real, 60 shown).
// prototype-nx (2026-12-08): r101-r102 had a mode 2 (x3, 20 real).
// The present path keeps its multi-frame form (kMaxGens) with the one mode.
// prototype-nx (2026-12-10, r111): 0.
// prototype-nx (2026-12-10, r111): modes 2 and 3, still one generated
// frame per real one, the real frames held at 25 / 20 (50 / 40 shown). On the 60 Hz display those images last one or two
// refreshes (the present thread spaces them evenly in time; the display rounds each to a refresh).
REXCVAR_DEFINE_INT32(renut_lsfg_mode, 0, "Renut",
                     "Frame generation (LSFG), one generated frame per real one: 1 the real frames held at 30 (60 "
                     "shown), 2 at 25 (50 shown), 3 at 20 (40 shown); 0 off (the default since r111). Renut's menu "
                     "changes it at once")
    .range(0, 3);
REXCVAR_DEFINE_BOOL(renut_lsfg_performance, true, "Renut",
                    "LSFG's light (performance) network, as colosia-nx runs it");
REXCVAR_DEFINE_INT32(renut_lsfg_flow, 4, "Renut",
                     "LSFG's flow scale divisor (1, 2 or 4; colosia-nx: 4)")
    .range(1, 4);
REXCVAR_DEFINE_INT32(renut_lsfg_dump, 0, "Renut",
                     "LSFG check: this many dumps (from 2 minutes on, one every 10 s) of the previous real, the generated and the new real "
                     "picture into the port's folder, lsfgdump (raw RGBA, w and h first)")
    .range(0, 10);
// Port 732 (the user, 2026-12-11: "me and naga want to make sdmc:config/lsfg/ the default folder so you dont need
// multiple copies for ports / emus"): the shader cache is read from this folder first (<folder>/Cache/Performance and
// /Quality, one copy for every port and emulator that runs LSFG), then from the port's own folder (<the NRO's folder>/
// lsfg/Cache/..., where the installer put it before). "": the port's own folder only.
// Port 733 (naga's layout, the user's message: "keep the Cache level. Just add Deko3D under it, like Cemu-nx does"):
// the shared folder holds <folder>/Lossless.dll and <folder>/Cache/Deko3D/{Performance,Quality}; Cemu-nx keeps the
// Switch 2 shaders in Cache/Drako3D: different code that the loader cannot tell apart, so each in a folder of its own.
REXCVAR_DEFINE_STRING(renut_lsfg_folder, "sdmc:/config/lsfg", "Renut",
                      "LSFG's shared folder: its shader cache is read from <folder>/Cache/Deko3D/Performance and /Quality "
                      "first (one copy for every port and emulator), then from the port's own lsfg/Cache. \"\": the "
                      "port's own folder only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 742 (blacklight_reswitch 1.2.1, its prototype_lsfg_low_latency of 2026-12-11; lemasterxar5, GPL-3.0): 25 x2 and
// 20 x2 were held on the present thread (the real image kept its share before the slot was freed), so the game had
// already drawn its next frame, which waited a whole job for a slot: up to 40 / 50 ms more before each real frame
// reached the screen. Now the game's own limiter (renutFrameLimit, at the end of its Swap) holds 25 / 20: a frame
// reaches the present thread with nothing queued before it, and its slot is free as soon as its real image is up.
// Hardened: held only while the generator runs (without its shader cache the game was held at 25 / 20 for nothing).
// Port 750: 30 x2 too. Its real frames are held at 30 by the display's refreshes, so with no frame cap (LSFG runs only
// with a cap of 40 or more, or none) the game drew ahead and its frame waited for a slot the same way.
REXCVAR_DEFINE_BOOL(renut_lsfg_low_latency, true, "Renut",
                    "LSFG: the game's frame limiter holds its real frames at 30, 25 or 20 (no frame queued behind the one "
                    "on screen). false: the present thread and the display hold them, as before (one more interval of "
                    "latency)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_lsfg_max_height, 720, "Renut",
                     "The generator works at the output size up to this many lines (docked 1080p: 1280x720, blitted)")
    .range(360, 1080);
//. The generated frame's height for each console
// mode, the game menu's two rows. 0, the default, follows renut_lsfg_max_height, so a port's file and every picture
// are as they were until a player picks a size; a value outside 360-1080 is taken as 0. Never above the display's own
// size (the generator works at the display's size when this is larger). The menu changes them at once: the generator
// and its images are made anew for the new size (the present thread idle first), as for any other size change.
REXCVAR_DEFINE_INT32(renut_lsfg_height_handheld, 0, "Renut",
                     "LSFG, handheld: the generated frame's height in lines (360-1080; the generator works at that "
                     "size and the frame is scaled to the screen). 0: renut_lsfg_max_height")
    .range(0, 1080);
REXCVAR_DEFINE_INT32(renut_lsfg_height_docked, 0, "Renut",
                     "LSFG, docked: the generated frame's height in lines (360-1080). 0: renut_lsfg_max_height")
    .range(0, 1080);
// LSFG GPU round (2026-12-17; the task: the same output, each
// change behind its own key). Three changes, each with an in-run A/B target that puts the old form back for its off
// half, and renut_lsfg_check, which runs both forms on one frame and compares the bytes.
REXCVAR_DEFINE_BOOL(renut_lsfg_waves, true, "Renut",
                    "LSFG: the chain's dispatches sorted into waves by what they read and write, one wait between two "
                    "waves (41 a generated frame) instead of one before nearly every dispatch (84). The same texels "
                    "(backend/lsfg_order.h; A/B 640). false: the graph's own order, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_lsfg_direct_out, true, "Renut",
                    "LSFG: where the generator works at the display's size (handheld; docked at 720p), its last pass "
                    "writes the generated frame straight into the image the present thread shows, with no copy of it "
                    "in between. The same texels (A/B 641). false: into the generator's own image, then copied")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_lsfg_real_from_history, true, "Renut",
                    "LSFG: where the generator works at the display's size, the present thread shows the real frame "
                    "from the generator's own copy of it (its history image), so the second copy made only for the "
                    "present thread is left out. The same texels (A/B 642). false: both copies, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_lsfg_scale_at_present, true, "Renut",
                    "LSFG: where the generator works below the display's size (docked 1080p: 1280x720), the generated "
                    "frame stays at the generator's size until the present thread's blit scales it straight into the "
                    "swap image: the same blit with the swap image as its target, in place of a blit into a "
                    "display-sized image and a full-size copy of that. With renut_lsfg_direct_out the last pass "
                    "then writes that image docked too. A/B 649. false: scaled on the game's queue, then copied")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
//.
REXCVAR_DEFINE_BOOL(renut_lsfg_draw_into_history, true, "Renut",
                    "LSFG: where the generator works at the display's size, Renut draws its picture (the scan-out "
                    "and the overlays) straight into the generator's history image of the frame, an RGBA8 image, "
                    "and the present thread shows the real frame from it: no copy of the picture is made on the "
                    "game's queue. The same texels (A/B 650; needs renut_lsfg_real_from_history). false: drawn into "
                    "an image of the swap images' format and blitted into the history image")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// (the two docked cuts: the picture drawn straight into the image the present
// thread shows, and the 2D blit in place of the copy engine).
REXCVAR_DEFINE_BOOL(renut_lsfg_draw_into_slot, true, "Renut",
                    "LSFG: where the generator works below the display's size (docked), Renut draws its picture into "
                    "one of two images of its own that each stay untouched for two frames, and the present thread "
                    "shows the real frame from there: the display-sized copy of the picture on the game's queue is "
                    "left out. The same texels (A/B 652). false: one image, copied for the present thread")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_lsfg_blit_copies, true, "Renut",
                    "LSFG: its copies between images of one format and size (the real frame into its swap image, the "
                    "picture into a display image) go through the 2D engine's blit, unfiltered, not the copy engine: "
                    "0.40 against 0.57 ms for 1280x720 on the console. The same bytes (A/B 653). false: the copy "
                    "engine, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(renut_lsfg_profile, 0.0, "Renut",
                      "LSFG: every this many seconds, log its GPU time a real frame by part (\"[lsfg gpu]\": the "
                      "picture's copies, the chain, the generated frame's copy, the present thread's copies), and by "
                      "A/B half for targets 640-642, 649, 650, 652 and 653. 0: off, nothing recorded")
    .range(0.0, 600.0)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_lsfg_profile_passes, false, "Renut",
                    "With renut_lsfg_profile: a wait and a timestamp after every dispatch, so the report lists the "
                    "chain by pass. The waits add time of their own: totals are read from a run without this")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(renut_lsfg_check, 0.0, "Renut",
                      "LSFG check: every this many seconds one frame's chain is run twice, as the keys above have it "
                      "and as it was before them, and the two generated frames (and the real frame against its "
                      "history copy) are read back and compared byte for byte (\"[lsfg check]\"). 0: off")
    .range(0.0, 600.0)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(NFSMW_MOTOR_BASE) || defined(RENUT_LSFG_WITHOUT_MENU)
// nfsmw-nx (2026-12-11): NFSMW does not build katamari_keys.cpp (cmake/nfsmw_287_app.cmake): no frame cap. Since
// 2026-12-18 it builds game_menu.cpp, so LSFG pauses with that menu open. LSFG stays off by default; renut_lsfg_mode alone turns it on. Port 761 (NFSMW-Renut, c7a35ed7)
// made the same general: RENUT_LSFG_WITHOUT_MENU.
namespace blur {
#if defined(NFSMW_MOTOR_BASE)
extern std::atomic<bool> g_renut_game_menu_open;  // game_menu.cpp
#else
inline std::atomic<bool> g_renut_game_menu_open{false};
#endif
}
static int BlurFrameCapNow() { return 0; }
#if defined(NFSMW_MOTOR_BASE)
namespace nfsmw::contador {
void FotogramaGenerado();  // nfsmw_motor/compat_app.cpp: Status Monitor's number counts the generated frames too
}
#endif
// nfsmw-nx (2026-12-12, port 742): katamari_keys.cpp's renutFrameLimit reads it in the base; NFSMW has no such limiter.
inline std::atomic<int> g_renut_lsfg_hold_fps{0};
#else
namespace blur {
extern std::atomic<bool> g_renut_game_menu_open;  // game_menu.cpp: Renut's menu open (LSFG pauses)
}
// katamari_keys.cpp: the frame cap in force (frames a second; 0 none; "Game" the game's own interval, PGR4's 30).
int BlurFrameCapNow();
// Port 742 (katamari_keys.cpp renutFrameLimit): the rate LSFG's 25 x2 / 20 x2 hold the game to, 0: none.
extern std::atomic<int> g_renut_lsfg_hold_fps;
#endif

namespace renut::gpu::lsfg_present {
namespace {

namespace backend = ::lsfg::backend;
namespace graph = ::lsfg::graph;

constexpr uint32_t kDescriptorSize = sizeof(DkImageDescriptor);
static_assert(sizeof(DkImageDescriptor) == sizeof(DkSamplerDescriptor));
static_assert(backend::uniform_buffer_stride % DK_UNIFORM_BUF_ALIGNMENT == 0);
static_assert(backend::max_texture_slots <= DK_NUM_TEXTURE_BINDINGS);
static_assert(backend::max_storage_slots <= DK_NUM_IMAGE_BINDINGS);
constexpr uint64_t kMemoryBudget = 128ull * 1024 * 1024;  // Cemu-nx's
constexpr uint8_t kHazardRead = 1, kHazardWritten = 2;
constexpr uint32_t kSlices = 4, kSliceSize = 256 * 1024;  // command memory: one slice per present, fenced

// The base (hand-off 6): LSFG's files in the port's own folder, the one its NRO runs from (pgr4-nx had
// sdmc:/switch/pgr4-nx): <folder>/lsfg/Cache/{Performance,Quality}, which the web installer fills, and
// <folder>/lsfgdump for renut_lsfg_dump.
std::string PortFolder() {
  return rex::filesystem::GetExecutableFolder().generic_string();
}
// Port 732: the folders the cache is read from, in order: renut_lsfg_folder's (sdmc:/config/lsfg by default), then
// the port's own.
std::vector<std::string> CacheDirectories(bool performance) {
  const char *mode = performance ? "/Performance" : "/Quality";
  std::vector<std::string> dirs;
  std::string shared = REXCVAR_GET(renut_lsfg_folder);
  while (!shared.empty() && (shared.back() == '/' || shared.back() == '\\'))
    shared.pop_back();
  if (!shared.empty())
    dirs.push_back(shared + "/Cache/Deko3D" + mode);  // port 733: the Switch's (deko3d) shaders, beside Drako3D's
  dirs.push_back(PortFolder() + "/lsfg/Cache" + mode);
  return dirs;
}

// The most lines the generator works at in the console's mode now: the mode's own key when it holds a size, else
// renut_lsfg_max_height. One place: the render thread (HistoryTargets) and the queue's thread (SubmitFrame) both ask.
uint32_t GeneratorMaxHeight() {
  const bool docked = banjo::renut_gpu::ConsoleModeDocked();
  int lines = docked ? REXCVAR_GET(renut_lsfg_height_docked) : REXCVAR_GET(renut_lsfg_height_handheld);
  if (lines < 360 || lines > 1080)  // 0 (not set), or a value no generator is made for
    lines = REXCVAR_GET(renut_lsfg_max_height);
  return uint32_t(std::clamp(lines, 360, 1080));
}

[[noreturn]] void Fail(const std::string &why) { throw std::runtime_error(why); }
std::string Name(::lsfg::ErrorCode code) { return std::string(::lsfg::error_name(code)); }

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

struct Block {
  DkMemBlock block = nullptr;
  Block() = default;
  Block(DkDevice dev, uint32_t size, uint32_t flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dev, AlignUp(std::max<uint32_t>(size, 1), DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    block = dkMemBlockCreate(&m);
    if (!block)
      Fail("out of memory");
  }
  ~Block() {
    if (block)
      dkMemBlockDestroy(block);
  }
  Block(const Block &) = delete;
  Block &operator=(const Block &) = delete;
  void *cpu() const { return dkMemBlockGetCpuAddr(block); }
  DkGpuAddr gpu() const { return dkMemBlockGetGpuAddr(block); }
};

DkImageFormat FormatOf(graph::Format format) {
  switch (format) {
    case graph::Format::rgba8: return DkImageFormat_RGBA8_Unorm;
    case graph::Format::r8: return DkImageFormat_R8_Unorm;
    case graph::Format::rgba16f: return DkImageFormat_RGBA16_Float;
  }
  return DkImageFormat_None;
}

void DescribeSampler(uint32_t index, DkSampler *sampler) {
  dkSamplerDefaults(sampler);
  sampler->minFilter = DkFilter_Linear;
  sampler->magFilter = DkFilter_Linear;
  sampler->mipFilter = DkMipFilter_Linear;
  const bool edge = index == uint32_t(graph::Sampler::edge) || index == backend::introduced_sampler;
  for (DkWrapMode &mode : sampler->wrapMode)
    mode = edge ? DkWrapMode_ClampToEdge : DkWrapMode_ClampToBorder;
  if (index == uint32_t(graph::Sampler::border_white))
    for (auto &channel : sampler->borderColor)
      channel.value_f = 1.0f;
}

// An RGBA8 image of its own (history: blitted into, sampled; generated: written by the chain, blitted out).
struct OwnImage {
  std::unique_ptr<Block> memory;
  DkImageLayout layout{};
  DkImage image{};
  uint32_t w = 0, h = 0;
  OwnImage(DkDevice dev, uint32_t width, uint32_t height, DkImageFormat format = DkImageFormat_RGBA8_Unorm)
      : w(width), h(height) {
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, dev);
    m.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine |
              (format == DkImageFormat_RGBA8_Unorm ? uint32_t(DkImageFlags_UsageLoadStore) : 0u);
    m.format = format;
    m.dimensions[0] = width;
    m.dimensions[1] = height;
    dkImageLayoutInitialize(&layout, &m);
    memory = std::make_unique<Block>(dev, uint32_t(dkImageLayoutGetSize(&layout)),
                                     DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image | DkMemBlockFlags_ZeroFillInit);
    dkImageInitialize(&image, &layout, memory->block, 0);
  }
};

// renut_lsfg_profile_passes: a wait and a timestamp after a dispatch of this chain slot (defined with the profile).
void ProfPassMark(DkCmdBuf cmd, uint32_t chain_slot);

class FrameGen {
 public:
  // LSFG GPU round (2026-12-17): how a frame's chain is recorded.
  struct Options {
    bool waves = false;     // renut_lsfg_waves: the dispatches in waves (lsfg_order.h); false: the graph's own order
    int direct_slot = -1;   // renut_lsfg_direct_out: 0 / 1, the last pass stores into that output (SetOutputs); -1: its own image
    bool pass_marks = false;  // renut_lsfg_profile_passes
  };
  static constexpr uint32_t kOutputs = 2;  // the present's two slots

  FrameGen(DkDevice dev, uint32_t width, uint32_t height, uint32_t flow, bool performance, uint32_t generated_frames)
      : device_(dev), w_(width), h_(height) {
    config_.performance = performance;
    config_.generated_frames = std::clamp(generated_frames, 1u, graph::max_generated_frames);
    config_.flow_numerator = 1;
    config_.flow_denominator = flow >= 3 ? 4u : flow >= 2 ? 2u : 1u;

    // Port 732: the shared folder first, then the port's own; the first that reads.
    auto code = ::lsfg::ErrorCode{};
    std::string tried;
    bool read = false;
    for (const std::string &dir : CacheDirectories(performance)) {
      code = ::lsfg::cache::read(dir.c_str(), cache_);
      if (::lsfg::succeeded(code)) {
        REXLOG_INFO("[lsfg] shader cache from {}", dir);
        read = true;
        break;
      }
      tried += (tried.empty() ? "" : ", ") + dir;
    }
    if (!read)
      Fail("shader cache not readable (" + Name(code) + "): prepare it from your own Lossless.dll into "
           "sdmc:/config/lsfg/Cache/Deko3D (the web installer does it; tried " + tried + ")");
    if (const auto code = graph::build(config_, cache_.graph); !::lsfg::succeeded(code))
      Fail("no chain for this configuration (" + Name(code) + ")");
    ::lsfg::cache::describe(cache_.header, cache_.graph);
    {
      std::vector<::lsfg::cache::PassEntry> passes;
      std::vector<::lsfg::cache::SlotEntry> slots;
      for (const auto &pass : cache_.passes) {
        auto entry = pass.entry;
        entry.slot_first = uint32_t(slots.size());
        passes.push_back(entry);
        slots.insert(slots.end(), pass.slots.begin(), pass.slots.end());
      }
      if (const auto code = ::lsfg::cache::validate(cache_.header, passes, slots, cache_.graph); !::lsfg::succeeded(code))
        Fail("the prepared shaders do not fit this configuration (" + Name(code) + ")");
    }
    if (const auto code = backend::schedule(cache_.graph, schedule_); !::lsfg::succeeded(code))
      Fail("the chain cannot be scheduled (" + Name(code) + ")");
    if (schedule_.cycle == 0)
      Fail("an empty schedule");

    // The passes' code in one block.
    {
      std::vector<uint32_t> offsets;
      backend::Arena arena;
      for (const auto &pass : cache_.passes) {
        ::lsfg::dksh::FileHeader header;
        std::memcpy(&header, pass.dksh.data(), sizeof(header));
        offsets.push_back(arena.place(header.code_size, DK_SHADER_CODE_ALIGNMENT));
      }
      (void)arena.place(DK_SHADER_CODE_UNUSABLE_SIZE, 1);
      if (arena.overflowed())
        Fail("its shaders do not fit in one code block");
      code_ = std::make_unique<Block>(device_, uint32_t(arena.block_size()),
                                      DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
      auto *bytes = static_cast<uint8_t *>(code_->cpu());
      shaders_.assign(cache_.passes.size(), DkShader{});
      for (size_t i = 0; i < cache_.passes.size(); ++i) {
        const auto &pass = cache_.passes[i];
        ::lsfg::dksh::FileHeader header;
        std::memcpy(&header, pass.dksh.data(), sizeof(header));
        std::memcpy(bytes + offsets[i], pass.dksh.data() + header.control_size, header.code_size);
        DkShaderMaker maker;
        dkShaderMakerDefaults(&maker, code_->block, offsets[i]);
        maker.control = pass.dksh.data();
        dkShaderInitialize(&shaders_[i], &maker);
        ::lsfg::dksh::ComputeProgram program;
        if (::lsfg::succeeded(::lsfg::dksh::validate(
                std::span<const std::uint8_t>(pass.dksh.data(), pass.dksh.size()), program)))
          max_scratch_ = std::max(max_scratch_, program.per_warp_scratch_bytes);
        if (!dkShaderIsValid(&shaders_[i]))
          Fail("one of its shaders would not load");
      }
    }

    if (max_scratch_ > (64u << 10))
      Fail("its shaders need " + std::to_string(max_scratch_) + " bytes of scratch a warp, the queue has 65536");
    const backend::Request request{
        .config = config_,
        .precision = ::lsfg::cache::Precision::high,
        .output = {width, height},
        .memory_budget_bytes = kMemoryBudget,
    };
    backend::Rejection why;
    if (!backend::accept(cache_, request, plan_, why))
      Fail("the chain cannot run at " + std::to_string(width) + "x" + std::to_string(height) + " (" +
           std::string(why.reason) + ")");
    if (const auto code = backend::describe(cache_.graph, layout_); !::lsfg::succeeded(code))
      Fail("its descriptors cannot be laid out (" + Name(code) + ")");
    for (uint32_t d = 0; d < cache_.graph.dispatches.size(); ++d)
      for (uint32_t phase = 0; phase < cache_.graph.dispatches[d].variant_count; ++phase) {
        backend::DispatchBinding binding;
        if (const auto code = backend::bind(cache_, plan_, layout_, d, phase, binding); !::lsfg::succeeded(code))
          Fail("dispatch " + std::to_string(d) + " cannot be bound (" + Name(code) + ")");
      }

    // The history and generated frames as images of their own, the rest one zero-filled block.
    const size_t count = plan_.images.size();
    std::vector<DkImageLayout> layouts(count);
    std::vector<uint32_t> offsets(count, 0);
    std::vector<bool> owned(count, false);
    images_.assign(count, DkImage{});
    chain_.assign(count, nullptr);
    backend::Arena arena;
    for (uint32_t i = 0; i < count; ++i) {
      const auto &image = plan_.images[i];
      if (image.role == graph::ImageRole::history || image.role == graph::ImageRole::generated) {
        auto made = std::make_unique<OwnImage>(device_, image.extent.width, image.extent.height);
        chain_[i] = &made->image;
        if (image.role == graph::ImageRole::history) {
          if (i >= graph::history_image_count)
            Fail("a history image out of place");
          history_[i] = std::move(made);
        } else {
          if (i != graph::history_image_count + generated_.size())
            Fail("a generated image out of place");
          generated_.push_back(std::move(made));
        }
        continue;
      }
      DkImageLayoutMaker maker;
      dkImageLayoutMakerDefaults(&maker, device_);
      // deko3d lays out 6..8 rows with one-gob tiles but describes the image with two (Cemu-nx's note).
      maker.flags = DkImageFlags_UsageLoadStore | (image.extent.height <= 8 ? DkImageFlags_CustomTileSize : 0u);
      maker.tileSize = DkTileSize_OneGob;
      maker.format = FormatOf(image.format);
      maker.dimensions[0] = image.extent.width;
      maker.dimensions[1] = image.extent.height;
      dkImageLayoutInitialize(&layouts[i], &maker);
      offsets[i] = arena.place(dkImageLayoutGetSize(&layouts[i]), dkImageLayoutGetAlignment(&layouts[i]));
      owned[i] = true;
    }
    if (!history_[0] || !history_[1] || generated_.size() != config_.generated_frames)
      Fail("unexpected history / output images");
    if (arena.overflowed())
      Fail("its images do not fit in one memory block");
    image_memory_ = std::make_unique<Block>(device_, uint32_t(arena.block_size()),
                                            DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image | DkMemBlockFlags_ZeroFillInit);
    for (uint32_t i = 0; i < count; ++i)
      if (owned[i]) {
        dkImageInitialize(&images_[i], &layouts[i], image_memory_->block, offsets[i]);
        chain_[i] = &images_[i];
      }

    image_descriptors_ = layout_.image_descriptors;
    // LSFG GPU round: kOutputs more descriptors after the chain's, for the images the last pass may store into
    // directly (SetOutputs; zero until then, and never bound before it).
    image_set_ = std::make_unique<Block>(device_, (image_descriptors_ + kOutputs) * kDescriptorSize,
                                         DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    std::memset(image_set_->cpu(), 0, size_t(image_descriptors_ + kOutputs) * kDescriptorSize);
    sampler_set_ = std::make_unique<Block>(device_, backend::sampler_descriptor_count * kDescriptorSize,
                                           DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    auto *table = static_cast<uint8_t *>(image_set_->cpu());
    for (uint32_t i = 0; i < layout_.images.size(); ++i) {
      const auto &entry = layout_.images[i];
      if (i >= chain_.size() || !chain_[i])
        continue;
      DkImageView view;
      dkImageViewDefaults(&view, chain_[i]);
      if (entry.sampled != backend::no_descriptor)
        dkImageDescriptorInitialize(reinterpret_cast<DkImageDescriptor *>(table + entry.sampled * kDescriptorSize), &view,
                                    false, false);
      if (entry.storage != backend::no_descriptor)
        dkImageDescriptorInitialize(reinterpret_cast<DkImageDescriptor *>(table + entry.storage * kDescriptorSize), &view,
                                    true, false);
    }
    auto *samplers = static_cast<uint8_t *>(sampler_set_->cpu());
    for (uint32_t i = 0; i < backend::sampler_descriptor_count; ++i) {
      DkSampler sampler;
      DescribeSampler(i, &sampler);
      dkSamplerDescriptorInitialize(reinterpret_cast<DkSamplerDescriptor *>(samplers + i * kDescriptorSize), &sampler);
    }
    if (plan_.uniform_buffers) {
      uniforms_ = std::make_unique<Block>(device_, plan_.uniform_buffers * backend::uniform_buffer_stride,
                                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
      auto *u = static_cast<uint8_t *>(uniforms_->cpu());
      for (uint32_t i = 0; i < plan_.uniform_buffers; ++i) {
        const graph::ConstantBuffer contents = graph::constant_buffer(i, config_);
        std::memcpy(u + i * backend::uniform_buffer_stride, &contents, sizeof(contents));
      }
    }
    hazards_.assign(cache_.graph.images.size(), 0);
    hazard_images_.reserve(cache_.graph.images.size());
    // LSFG GPU round (renut_lsfg_waves): each phase's dispatches in waves, made and checked here once. A phase that
    // cannot be ordered, or whose waves fail the check against the graph's order, leaves every phase in the graph's
    // own order (the form before).
    uint32_t waits_plain = 0, waits_waves = 0;
    waves_.assign(schedule_.cycle, {});
    for (uint32_t phase = 0; phase < schedule_.cycle; ++phase) {
      std::vector<lsfg_order::Step> plain;
      if (!lsfg_order::Waves(cache_.graph, phase, waves_[phase]) ||
          !lsfg_order::SameResult(cache_.graph, phase, waves_[phase]) ||
          !lsfg_order::GraphOrder(cache_.graph, phase, plain) ||
          lsfg_order::Waits(waves_[phase]) > lsfg_order::Waits(plain)) {
        REXLOG_WARN("[lsfg] phase {}: the chain's waves were not made or failed their check: the graph's own order", phase);
        waves_.clear();
        break;
      }
      waits_plain = std::max(waits_plain, lsfg_order::Waits(plain));
      waits_waves = std::max(waits_waves, lsfg_order::Waits(waves_[phase]));
    }
    REXLOG_INFO("[lsfg] ready {}x{} {} flow 1/{} x{}: {} passes, {} dispatches, cycle {}, warmup {}, {:.1f} MiB own, scratch {}; "
                "waits a frame: {} in the graph's order, {}",
                width, height, performance ? "performance" : "quality", config_.flow_denominator,
                config_.generated_frames + 1, cache_.passes.size(), cache_.graph.dispatches.size(), schedule_.cycle,
                schedule_.warmup_frames, double(arena.used()) / 1048576.0, max_scratch_, waits_plain,
                waves_.empty() ? std::string("no waves") : std::to_string(waits_waves) + " in waves");
  }

  const DkImage &Input() const { return History(phase_); }
  uint32_t InputIndex() const { return phase_ % graph::history_image_count; }
  // LSFG GPU round (renut_lsfg_draw_into_history): the history images are the caller's (two RGBA8 images of the
  // generator's size that Renut draws into) in place of the generator's own, which are freed. Their descriptors are
  // written here: the caller has the queue idle of this chain and the present thread idle. The chain starts again (what
  // the old images held is gone). false: refused, nothing changed.
  bool SetHistory(const DkImage *a, const DkImage *b, uint32_t width, uint32_t height) {
    if (!a || !b || a == b || width != w_ || height != h_ || schedule_.cycle % graph::history_image_count != 0)
      return false;  // (an odd cycle would change the history image's turn at its wrap)
    const DkImage *images[graph::history_image_count] = {a, b};
    auto *table = static_cast<uint8_t *>(image_set_->cpu());
    for (uint32_t i = 0; i < graph::history_image_count; ++i) {
      if (i >= layout_.images.size() || layout_.images[i].sampled == backend::no_descriptor ||
          layout_.images[i].storage != backend::no_descriptor)
        return false;  // a history image the chain does not sample, or stores into: not this chain's form
    }
    for (uint32_t i = 0; i < graph::history_image_count; ++i) {
      DkImageView view;
      dkImageViewDefaults(&view, images[i]);
      dkImageDescriptorInitialize(
          reinterpret_cast<DkImageDescriptor *>(table + layout_.images[i].sampled * kDescriptorSize), &view, false, false);
      external_[i] = images[i];
      chain_[i] = images[i];
      history_[i].reset();
    }
    Reset();
    return true;
  }
  bool HasHistory(const DkImage *a, const DkImage *b) const { return external_[0] == a && external_[1] == b; }
  bool ExternalHistory() const { return external_[0] != nullptr; }
  // The phase moved on by one so that the next input is history image 'index' (a frame drawn into the other one's
  // turn); the chain starts again.
  void AlignInput(uint32_t index) {
    if (InputIndex() != index % graph::history_image_count && schedule_.cycle % graph::history_image_count == 0) {
      phase_ = (phase_ + 1) % schedule_.cycle;
      Reset();
    }
  }
  bool HasWaves() const { return !waves_.empty(); }
  // LSFG GPU round (renut_lsfg_direct_out): the two images the last pass may store into in place of the generator's
  // own (the present's display images of its slots): RGBA8, load / store, the generator's size, one generated frame.
  // Their descriptors are written here, so the caller has the queue idle of this chain (a new generator, or new
  // display images). false: none (the last pass keeps its own image).
  bool SetOutputs(const DkImage *a, const DkImage *b, uint32_t width, uint32_t height, DkImageFormat format) {
    outputs_ = false;
    if (!a || !b || width != w_ || height != h_ || format != DkImageFormat_RGBA8_Unorm || generated_.size() != 1)
      return false;
    auto *table = static_cast<uint8_t *>(image_set_->cpu());
    const DkImage *images[kOutputs] = {a, b};
    for (uint32_t i = 0; i < kOutputs; ++i) {
      DkImageView view;
      dkImageViewDefaults(&view, images[i]);
      dkImageDescriptorInitialize(
          reinterpret_cast<DkImageDescriptor *>(table + (image_descriptors_ + i) * kDescriptorSize), &view, true, false);
    }
    outputs_ = true;
    return true;
  }
  bool DirectOutputs() const { return outputs_; }
  const DkImage &History(uint32_t i) const {
    const uint32_t index = i % graph::history_image_count;
    return external_[index] ? *external_[index] : history_[index]->image;
  }
  uint32_t Phase() const { return phase_; }
  const DkImage &Generated(uint32_t i) const { return generated_.at(i)->image; }
  uint32_t GeneratedCount() const { return uint32_t(generated_.size()); }
  uint32_t width() const { return w_; }
  uint32_t height() const { return h_; }
  uint32_t flow() const { return config_.flow_denominator; }
  bool performance() const { return config_.performance; }
  void Reset() { frames_since_reset_ = 0; }
  bool Ready() const { return frames_since_reset_ > schedule_.warmup_frames; }

  // The real frame is in Input. A frame's chain is Begin, Dispatches for Phase, End, then Advance (true once the
  // generated frames are valid); it was one call, RecordInput, before the LSFG GPU round, which marks the profile
  // between the parts and may run a phase twice (renut_lsfg_check).
  void Begin(DkCmdBuf cmd) {
    dkCmdBufBindImageDescriptorSet(cmd, image_set_->gpu(), image_descriptors_ + kOutputs);
    dkCmdBufBindSamplerDescriptorSet(cmd, sampler_set_->gpu(), backend::sampler_descriptor_count);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    for (const uint32_t image : hazard_images_)
      hazards_[image] = 0;
    hazard_images_.clear();
  }
  // Every dispatch of the chain for 'phase'.
  void Dispatches(DkCmdBuf cmd, uint32_t phase, const Options &options) {
    const int direct = options.direct_slot >= 0 && options.direct_slot < int(kOutputs) && outputs_ ? options.direct_slot : -1;
    if (options.waves && phase < waves_.size() && waves_[phase].size() == cache_.graph.dispatches.size()) {
      for (const lsfg_order::Step &step : waves_[phase]) {
        if (step.wait)
          dkCmdBufBarrier(cmd, DkBarrier_Primitives, step.invalidate ? uint32_t(DkInvalidateFlags_Image) : 0u);
        backend::DispatchBinding binding;
        Bind(step.dispatch, phase, binding);
        Emit(cmd, binding, direct);
        if (options.pass_marks)
          ProfPassMark(cmd, cache_.graph.dispatches[step.dispatch].slot);
      }
      return;
    }
    for (uint32_t d = 0; d < cache_.graph.dispatches.size(); ++d) {
      Record(cmd, d, phase, direct);
      if (options.pass_marks)
        ProfPassMark(cmd, cache_.graph.dispatches[d].slot);
    }
  }
  void End(DkCmdBuf cmd) {
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
  }
  bool Advance() {
    phase_ = (phase_ + 1) % schedule_.cycle;
    ++frames_since_reset_;
    return Ready();
  }

 private:
  DkDevice device_;
  uint32_t w_, h_;
  graph::Config config_;
  ::lsfg::cache::Loaded cache_;
  backend::Schedule schedule_;
  backend::Plan plan_;
  backend::DescriptorLayout layout_;
  std::unique_ptr<Block> code_, image_memory_, image_set_, sampler_set_, uniforms_;
  std::vector<DkShader> shaders_;
  std::vector<DkImage> images_;
  std::vector<const DkImage *> chain_;
  std::array<std::unique_ptr<OwnImage>, 2> history_;
  std::array<const DkImage *, 2> external_{nullptr, nullptr};  // SetHistory's (then history_ is empty)
  std::vector<std::unique_ptr<OwnImage>> generated_;
  std::vector<uint8_t> hazards_;
  std::vector<uint32_t> hazard_images_;
  uint32_t image_descriptors_ = 0, phase_ = 0, frames_since_reset_ = 0;
  uint32_t max_scratch_ = 0;  // the passes' largest scratch a warp (the queue has 64 KB)
  std::vector<std::vector<lsfg_order::Step>> waves_;  // by phase (renut_lsfg_waves); empty: the graph's order only
  bool outputs_ = false;  // SetOutputs' descriptors are written

  void Barrier(DkCmdBuf cmd, uint32_t invalidate) {
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, invalidate);
    for (const uint32_t image : hazard_images_)
      hazards_[image] = 0;
    hazard_images_.clear();
  }
  void Mark(uint32_t image, uint8_t hazard) {
    if (hazards_[image] == 0)
      hazard_images_.push_back(image);
    hazards_[image] |= hazard;
  }
  void Bind(uint32_t dispatch, uint32_t phase, backend::DispatchBinding &binding) {
    if (const auto code = backend::bind(cache_, plan_, layout_, dispatch, phase, binding); !::lsfg::succeeded(code))
      Fail("dispatch " + std::to_string(dispatch) + " cannot be bound (" + Name(code) + ")");
  }
  // The graph's own order: a wait before a dispatch that touches what an earlier one of the stretch touched.
  void Record(DkCmdBuf cmd, uint32_t dispatch, uint32_t phase, int direct) {
    backend::DispatchBinding binding;
    Bind(dispatch, phase, binding);
    bool wait = false;
    uint32_t invalidate = 0;
    for (uint32_t i = 0; i < binding.texture_count; ++i)
      if (hazards_[binding.textures[i].image] & kHazardWritten) {
        wait = true;
        invalidate |= DkInvalidateFlags_Image;
      }
    for (uint32_t i = 0; i < binding.storage_count; ++i)
      if (hazards_[binding.storages[i].image] != 0)
        wait = true;
    if (wait)
      Barrier(cmd, invalidate);
    for (uint32_t i = 0; i < binding.texture_count; ++i)
      Mark(binding.textures[i].image, kHazardRead);
    for (uint32_t i = 0; i < binding.storage_count; ++i)
      Mark(binding.storages[i].image, kHazardWritten);
    Emit(cmd, binding, direct);
  }
  // One dispatch: its shader, textures, images and constants. direct 0 / 1: the generated frame's image is that output.
  void Emit(DkCmdBuf cmd, const backend::DispatchBinding &binding, int direct) {
    const DkShader *shader = &shaders_[binding.pass];
    dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &shader, 1);
    std::array<DkResHandle, backend::max_texture_slots> textures{};
    uint32_t texture_slots = 0;
    for (uint32_t i = 0; i < binding.texture_count; ++i) {
      const auto &t = binding.textures[i];
      textures[t.slot] = dkMakeTextureHandle(t.descriptor, t.sampler);
      texture_slots = std::max(texture_slots, t.slot + 1);
    }
    if (texture_slots)
      dkCmdBufBindTextures(cmd, DkStage_Compute, 0, textures.data(), texture_slots);
    std::array<DkResHandle, backend::max_storage_slots> storages{};
    uint32_t storage_slots = 0;
    for (uint32_t i = 0; i < binding.storage_count; ++i) {
      const auto &st = binding.storages[i];
      // renut_lsfg_direct_out: the first (only) generated image is the slot's display image.
      const bool out = direct >= 0 && st.image == graph::history_image_count;
      storages[st.slot] = dkMakeImageHandle(out ? image_descriptors_ + uint32_t(direct) : st.descriptor);
      storage_slots = std::max(storage_slots, st.slot + 1);
    }
    if (storage_slots)
      dkCmdBufBindImages(cmd, DkStage_Compute, 0, storages.data(), storage_slots);
    if (binding.uniform_slot != backend::no_slot)
      dkCmdBufBindUniformBuffer(cmd, DkStage_Compute, binding.uniform_slot,
                                uniforms_->gpu() + binding.uniform_buffer * backend::uniform_buffer_stride,
                                backend::uniform_buffer_stride);
    dkCmdBufDispatchCompute(cmd, binding.groups_x, binding.groups_y, 1);
  }
};


// ---------------------------------------------------------------------------------------------------------------------
// The presentation, as colosia-nx's (refs/colosia-nx/.../deko3d/render.cpp presentWorker, v164-v173): while LSFG is on
// Renut draws its picture into an image of its own (present.cpp) instead of a swap image; SubmitFrame (the thread that
// owns Renut's queue) copies it into the display images of a slot (two slots), runs the chain and copies the generated
// frame beside it, then hands the slot to the present thread. That thread has its own queue: for each job it waits for
// the slot's images, then acquires a swap image, copies, presents the generated frame with its interval, and the real
// one the same way. Pacing (colosia's v155): each image one refresh at least; the generated one half of the measured
// real interval, so the picture runs at twice the real rate; the slots' backpressure holds the game to 30 real frames.
// ---------------------------------------------------------------------------------------------------------------------
struct Job {
  uint32_t k = 0;
  uint32_t gens = 0;  // generated frames shown before the real one (0: not ready yet)
  int interval_gen = 1, interval_real = 1;
  double step_ns = 0;  // the measured real interval over gens + 1: each image's time on screen
  bool hold = false;  // r111's modes 2 / 3: the real image too keeps its step before the slot is freed (holds 25 / 20)
  // LSFG GPU round (2026-12-17): the image the real frame is shown from (the slot's display image, or with
  // renut_lsfg_real_from_history the generator's history image), and whether an image goes into the swap image through
  // the 2D engine's converting blit (RGBA8 into BGRA8 swap images) instead of a plain copy.
  const DkImage *real = nullptr;
  bool real_blit = false, gen_blit = false;
  // renut_lsfg_scale_at_present: the generated frame's image and its size (the display's, or the generator's: the
  // present thread's blit then scales it).
  const DkImage *gen = nullptr;
  uint32_t gen_w = 0, gen_h = 0;
  uint8_t bin = 0;  // the profile's A/B bin
};
constexpr uint32_t kMaxGens = 1;  // x2 only (r101-r102's x3 removed 2026-12-08)
constexpr uint32_t kKeptFirst = 2;  // FrameImages::kept and BeforeDraw: Renut's two kept targets, after the history images

// LSFG GPU round (2026-12-17, renut_lsfg_profile): GPU timestamps around the parts of a frame's work on the game's
// queue (one set a command slice, read when the slice's fence has passed) and around the present thread's two copies.
// A mark closes the span since the mark before it; the first one of a frame only opens.
constexpr uint32_t kProfMarks = 160;  // a frame's marks at most (the copies, and a dispatch each with the passes on)
enum : uint8_t { kProfStart, kProfRealCopy, kProfIn, kProfChain, kProfOut, kProfPass0 /* + the chain slot */ };
constexpr uint32_t kProfLabels = kProfPass0 + 32;
// The round's A/B targets (643-648 were six small changes that measured nothing on the console and were taken out).
constexpr int kAbWaves = 640, kAbDirectOut = 641, kAbRealFromHistory = 642, kAbScaleAtPresent = 649, kAbDrawIntoHistory = 650;
// (651 was a change that could not work: libnx gives out one swap image at a time.)
constexpr int kAbDrawIntoSlot = 652, kAbBlitCopies = 653;
constexpr int kAbTargets[] = {kAbWaves,          kAbDirectOut,    kAbRealFromHistory, kAbScaleAtPresent,
                              kAbDrawIntoHistory, kAbDrawIntoSlot, kAbBlitCopies};
constexpr uint32_t kProfBins = 1 + uint32_t(std::size(kAbTargets));  // 0: everything on; then each target's off half
struct Prof {
  std::unique_ptr<Block> block;  // kSlices * kProfMarks reports of 16 bytes, then 2 slots x 4 for the present thread
  uint32_t slice = 0, count[kSlices]{};
  uint8_t labels[kSlices][kProfMarks]{};
  uint8_t bin[kSlices]{};
  bool live[kSlices]{}, skip[kSlices]{};
  uint64_t ns[kProfLabels]{}, calls[kProfLabels]{}, frames = 0, bad = 0;  // since the last report
  uint64_t bin_ns[kProfBins]{}, bin_frames[kProfBins]{};                   // the whole run
  // The present thread's (under State::mutex): [0] the generated frame's copy, [1] the real frame's.
  uint64_t present_ns[2]{}, present_n[2]{};
  uint64_t bin_present_ns[kProfBins]{}, bin_present_jobs[kProfBins]{};
  uint64_t report_ns = 0;
};

struct State {
  // Renut's queue (the thread that owns it at the present).
  DkDevice device = nullptr;
  DkQueue queue = nullptr;
  DkCmdBuf cmd = nullptr;
  std::unique_ptr<Block> commands;
  DkFence fences[kSlices]{};
  bool fence_used[kSlices]{};
  uint32_t slice = 0;
  std::unique_ptr<FrameGen> gen;
  uint32_t failed_key = 0;  // the configuration that failed (not tried again until it changes)
  uint64_t last_ns = 0;
  double real_ema_ns = 0;
  uint64_t real = 0, shown = 0, report_ns = 0;
  std::unique_ptr<Block> dump;  // renut_lsfg_dump
  uint32_t dump_w = 0, dump_h = 0;
  // The display images of the two slots (the swap chain's format and size).
  std::unique_ptr<OwnImage> disp_real[2], disp_gen[2][kMaxGens];
  // renut_lsfg_scale_at_present: disp_gen is of the generator's size; the display-sized images of the form before,
  // made when a frame asks for it (the A/B's off half).
  std::unique_ptr<OwnImage> disp_full[2];
  uint32_t disp_gen_w = 0, disp_gen_h = 0;
  DkImageFormat disp_format = DkImageFormat_None;
  DkFence ready[2]{};  // Renut's queue: the slot's images written
  DkFence done[2]{};   // the present queue: the slot's images copied out
  bool done_used[2]{};
  uint32_t next_k = 0;
  // LSFG GPU round (2026-12-17).
  DkImageFormat disp_gen_format = DkImageFormat_None;  // RGBA8 with renut_lsfg_direct_out, else the swap images'
  uint32_t disp_w = 0, disp_h = 0;
  // The image of Renut's the slot's job shows its real frame from: 0 / 1 a history image, 2 / 3 a kept target
  // (renut_lsfg_draw_into_slot); -1: the slot's own display image. BeforeDraw waits by this number.
  int real_from[2] = {-1, -1};
  bool history_refused = false;  // this generator would not take Renut's history images (not asked again)
  Prof prof;
  std::unique_ptr<Block> check;  // renut_lsfg_check's read-backs
  uint64_t check_bytes = 0, next_check_ns = 0, checks = 0, check_failures = 0;
  // The present thread.
  plume::Deko3DSwapChain *swap = nullptr;
  DkQueue present_queue = nullptr;
  DkCmdBuf present_cmd = nullptr;
  std::unique_ptr<Block> present_commands;
  std::mutex mutex;
  std::condition_variable cv;
  std::deque<Job> jobs;
  bool busy[2]{};
  bool active = false;  // the present thread has presented since the last Drain
  int interval_now = 1;
};
State g_state;

uint64_t NowNs() { return armTicksToNs(armGetSystemTick()); }

// renut_lsfg_profile. The marks of the game's queue: the thread that owns that queue.
DkGpuAddr ProfAddr(const Prof &p, uint32_t index) { return p.block->gpu() + uint64_t(index) * 16; }
volatile uint64_t *ProfReport(const Prof &p, uint32_t index) {
  return static_cast<volatile uint64_t *>(p.block->cpu()) + size_t(index) * 2;  // the counter, then the timestamp
}
void ProfBegin(uint32_t slice, uint8_t bin) {
  Prof &p = g_state.prof;
  if (!p.block)
    return;
  p.slice = slice;
  p.count[slice] = 0;
  p.bin[slice] = bin;
  p.live[slice] = true;
  p.skip[slice] = false;
  for (uint32_t m = 0; m < kProfMarks; ++m)
    ProfReport(p, slice * kProfMarks + m)[1] = 0;
}
void ProfMark(DkCmdBuf cmd, uint8_t label) {
  Prof &p = g_state.prof;
  if (!p.block || !p.live[p.slice] || p.count[p.slice] >= kProfMarks || label >= kProfLabels)
    return;
  uint32_t &n = p.count[p.slice];
  dkCmdBufReportCounter(cmd, DkCounter_Timestamp, ProfAddr(p, p.slice * kProfMarks + n));
  p.labels[p.slice][n++] = label;
}
void ProfPassMark(DkCmdBuf cmd, uint32_t chain_slot) {
  Prof &p = g_state.prof;
  if (!p.block || !p.live[p.slice] || p.count[p.slice] + 8 >= kProfMarks)  // room kept for the frame's last marks
    return;
  dkCmdBufBarrier(cmd, DkBarrier_Primitives, 0);
  ProfMark(cmd, uint8_t(kProfPass0 + std::min<uint32_t>(chain_slot, kProfLabels - kProfPass0 - 1)));
}
// The slice's fence has passed: its marks are written.
void ProfCollect(uint32_t slice) {
  Prof &p = g_state.prof;
  if (!p.block || !p.live[slice])
    return;
  p.live[slice] = false;
  const uint32_t n = p.count[slice];
  if (p.skip[slice] || n < 2)
    return;
  uint64_t ts[kProfMarks];
  for (uint32_t m = 0; m < n; ++m) {
    ts[m] = ProfReport(p, slice * kProfMarks + m)[1];
    if (ts[m] == 0 || (m && ts[m] < ts[m - 1])) {
      ++p.bad;  // a mark the GPU did not write, or out of order: the frame is left out
      return;
    }
  }
  for (uint32_t m = 1; m < n; ++m) {
    p.ns[p.labels[slice][m]] += dkTimestampToNs(ts[m] - ts[m - 1]);
    ++p.calls[p.labels[slice][m]];
  }
  ++p.frames;
  const uint8_t bin = p.bin[slice] < kProfBins ? p.bin[slice] : 0;
  p.bin_ns[bin] += dkTimestampToNs(ts[n - 1] - ts[0]);
  ++p.bin_frames[bin];
}
uint8_t ProfBin(int ab) {
  for (uint32_t i = 0; i < std::size(kAbTargets); ++i)
    if (ab == kAbTargets[i])
      return uint8_t(1 + i);
  return 0;
}
void ProfReportLines(uint64_t now) {
  State &st = g_state;
  Prof &p = st.prof;
  uint64_t present_ns[2], present_n[2], bin_present_ns[kProfBins], bin_present_jobs[kProfBins];
  {
    std::lock_guard lock(st.mutex);
    for (int j = 0; j < 2; ++j) {
      present_ns[j] = p.present_ns[j];
      present_n[j] = p.present_n[j];
      p.present_ns[j] = p.present_n[j] = 0;
    }
    for (uint32_t b = 0; b < kProfBins; ++b) {
      bin_present_ns[b] = p.bin_present_ns[b];
      bin_present_jobs[b] = p.bin_present_jobs[b];
    }
  }
  if (p.frames) {
    const double f = 1e6 * double(p.frames);
    double chain = double(p.ns[kProfChain]), total = 0;
    std::string passes;
    const auto slots = ::lsfg::shaders::chain_slots();
    for (uint32_t l = kProfPass0; l < kProfLabels; ++l) {
      if (!p.calls[l])
        continue;
      chain += double(p.ns[l]);
      const uint32_t slot = l - kProfPass0;
      passes += fmt::format("{}{} {:.3f} x{:.1f}", passes.empty() ? "" : ", ",
                            slot < slots.size() ? std::string(slots[slot].name) : std::to_string(slot), double(p.ns[l]) / f,
                            double(p.calls[l]) / double(p.frames));
    }
    for (uint32_t l = 0; l < kProfLabels; ++l)
      total += double(p.ns[l]);
    const double gen_copy = present_n[0] ? double(present_ns[0]) / (1e6 * double(present_n[0])) : 0.0;
    const double real_copy = present_n[1] ? double(present_ns[1]) / (1e6 * double(present_n[1])) : 0.0;
    REXLOG_INFO("[lsfg gpu] {} real frames: {:.3f} ms a real frame on the game's queue (the real picture into its "
                "display image {:.3f}, into the history image {:.3f}, the chain {:.3f}, the generated frame out {:.3f}); "
                "the present thread's copies: a generated frame {:.3f} ms, a real one {:.3f} ms ({} and {} of them); "
                "{} frames left out",
                p.frames, total / f, double(p.ns[kProfRealCopy]) / f, double(p.ns[kProfIn]) / f, chain / f,
                double(p.ns[kProfOut]) / f, gen_copy, real_copy, present_n[0], present_n[1], p.bad);
    if (!passes.empty())
      REXLOG_INFO("[lsfg gpu] the chain by pass, a wait after every dispatch (ms a real frame, dispatches a frame): {}; "
                  "the rest {:.3f}", passes, double(p.ns[kProfChain]) / f);
  }
  // By A/B half, the whole run so far: the frames with nothing of LSFG's off against each target's off frames.
  static const char *const kNames[kProfBins] = {"",
                                                "renut_lsfg_waves",
                                                "renut_lsfg_direct_out",
                                                "renut_lsfg_real_from_history",
                                                "renut_lsfg_scale_at_present",
                                                "renut_lsfg_draw_into_history",
                                                "renut_lsfg_draw_into_slot",
                                                "renut_lsfg_blit_copies"};
  const auto per = [](uint64_t ns, uint64_t n) { return n ? double(ns) / (1e6 * double(n)) : 0.0; };
  for (uint32_t b = 1; b < kProfBins; ++b) {
    if (!p.bin_frames[b] || !p.bin_frames[0])
      continue;
    const double on = per(p.bin_ns[0], p.bin_frames[0]), off = per(p.bin_ns[b], p.bin_frames[b]);
    const double pon = per(bin_present_ns[0], bin_present_jobs[0]), poff = per(bin_present_ns[b], bin_present_jobs[b]);
    REXLOG_INFO("[lsfg A/B] {} (target {}), whole run: the game's queue on {:.3f} ms a real frame ({} frames), off {:.3f} "
                "({}), on - off {:+.3f}; with the present thread's copies on {:.3f}, off {:.3f}, on - off {:+.3f}",
                kNames[b], kAbTargets[b - 1], on, p.bin_frames[0], off, p.bin_frames[b], on - off, on + pon,
                off + poff, on + pon - off - poff);
  }
  std::fill(std::begin(p.ns), std::end(p.ns), 0);
  std::fill(std::begin(p.calls), std::end(p.calls), 0);
  p.frames = p.bad = 0;
  p.report_ns = now;
}

void Blit(DkCmdBuf cmd, const DkImage &src, uint32_t sw, uint32_t sh, const DkImage &dst, uint32_t dw, uint32_t dh) {
  DkImageView sv, dv;
  dkImageViewDefaults(&sv, &src);
  dkImageViewDefaults(&dv, &dst);
  const DkImageRect sr{0, 0, 0, sw, sh, 1}, dr{0, 0, 0, dw, dh, 1};
  dkCmdBufBlitImage(cmd, &sv, &sr, &dv, &dr, (sw == dw && sh == dh) ? 0u : uint32_t(DkBlitFlag_FilterLinear), 0);
}

void Copy(DkCmdBuf cmd, const DkImage &src, const DkImage &dst, uint32_t w, uint32_t h) {
  DkImageView sv, dv;
  dkImageViewDefaults(&sv, &src);
  dkImageViewDefaults(&dv, &dst);
  const DkImageRect r{0, 0, 0, w, h, 1};
  dkCmdBufCopyImage(cmd, &sv, &r, &dv, &r, 0);
}

void Submit(DkQueue queue, DkCmdBuf cmd) {
  const DkCmdList list = dkCmdBufFinishList(cmd);
  dkQueueSubmitCommands(queue, list);
}

void PresentWorker() {
  State &st = g_state;
  for (;;) {
    Job job;
    {
      std::unique_lock lock(st.mutex);
      st.cv.wait(lock, [&] { return !st.jobs.empty(); });
      job = st.jobs.front();
    }
    plume::Deko3DSwapChain *swap = st.swap;
    const uint32_t k = job.k;
    const uint32_t w = swap->width, h = swap->height;
    dkCmdBufClear(st.present_cmd);
    dkCmdBufAddMemory(st.present_cmd, st.present_commands->block, k * 64 * 1024, 64 * 1024);
    // renut_lsfg_profile: the marks of this slot's last job (a whole job of the other slot ago), then this job's.
    static uint8_t prof_bin[2] = {0, 0};
    static bool prof_marked[2][2] = {{false, false}, {false, false}};
    const bool prof = st.prof.block != nullptr;
    if (prof) {
      uint64_t ns[2] = {0, 0};
      bool have[2] = {false, false};
      for (uint32_t j = 0; j < 2; ++j) {
        const uint32_t base = kSlices * kProfMarks + k * 4 + j * 2;
        const uint64_t a = ProfReport(st.prof, base)[1], b = ProfReport(st.prof, base + 1)[1];
        if (prof_marked[k][j] && a && b >= a) {
          ns[j] = dkTimestampToNs(b - a);
          have[j] = true;
        }
        ProfReport(st.prof, base)[1] = 0;
        ProfReport(st.prof, base + 1)[1] = 0;
        prof_marked[k][j] = false;
      }
      std::lock_guard lock(st.mutex);
      for (uint32_t j = 0; j < 2; ++j)
        if (have[j]) {
          st.prof.present_ns[j] += ns[j];
          ++st.prof.present_n[j];
        }
      if (have[1]) {  // a job: its real frame's copy, and its generated frame's when it had one
        st.prof.bin_present_ns[prof_bin[k]] += ns[0] + ns[1];
        ++st.prof.bin_present_jobs[prof_bin[k]];
      }
      prof_bin[k] = job.bin < kProfBins ? job.bin : 0;
    }
    dkQueueWaitFence(st.present_queue, &st.ready[k]);
    const auto show = [&](const DkImage &from, uint32_t fw, uint32_t fh, bool blit, int interval, bool generated) {
      const int target = dkQueueAcquireImage(st.present_queue, swap->swapchain);  // none held: waits for a free one
      dkCmdBufBarrier(st.present_cmd, DkBarrier_Full, DkInvalidateFlags_Image);
      const uint32_t mark = kSlices * kProfMarks + k * 4 + (generated ? 0u : 2u);
      if (prof)
        dkCmdBufReportCounter(st.present_cmd, DkCounter_Timestamp, ProfAddr(st.prof, mark));
      // LSFG GPU round: an RGBA8 image (renut_lsfg_direct_out's display image, a history image) into BGRA8 swap
      // images through the 2D engine's blit, which converts; the same size, unfiltered. Else the copy, as before.
      // renut_lsfg_scale_at_present: an image of the generator's size is scaled by the same blit (filtered).
      if (blit || fw != w || fh != h)
        Blit(st.present_cmd, from, fw, fh, swap->textures[uint32_t(target)]->image, w, h);
      else
        Copy(st.present_cmd, from, swap->textures[uint32_t(target)]->image, w, h);
      dkCmdBufBarrier(st.present_cmd, DkBarrier_Full, DkInvalidateFlags_Image);
      if (prof) {
        dkCmdBufReportCounter(st.present_cmd, DkCounter_Timestamp, ProfAddr(st.prof, mark + 1));
        prof_marked[k][generated ? 0 : 1] = true;
      }
      Submit(st.present_queue, st.present_cmd);
      if (interval != st.interval_now) {
        dkSwapchainSetSwapInterval(swap->swapchain, uint32_t(interval));
        st.interval_now = interval;
      }
      dkQueuePresentImage(st.present_queue, swap->swapchain, target);
#if defined(NFSMW_MOTOR_BASE)
      if (generated)
        nfsmw::contador::FotogramaGenerado();
#endif
      // colosia-nx's [lsfg pace] (v169): the images really presented, the interval before each (acquire returns as
      // the display frees an image: the cadence the eye sees), every 10 s.
      static uint64_t last = 0, start = 0;
      static uint32_t gens = 0, reals = 0, over25 = 0;
      static double sum_gen = 0, sum_real = 0, worst = 0;
      const uint64_t t = NowNs();
      if (last) {
        const double ms = double(t - last) / 1e6;
        (generated ? sum_gen : sum_real) += ms;
        worst = std::max(worst, ms);
        over25 += ms > 25.0;
      }
      (generated ? gens : reals) += 1;
      last = t;
      if (!start)
        start = t;
      if (t - start >= 10000000000ull) {
        const double sec = double(t - start) / 1e9;
        REXLOG_INFO("[lsfg pace] {:.0f} s: presented {:.1f} a second ({} generated, {} real); mean before a generated "
                    "{:.1f} ms, before a real {:.1f} ms; worst {:.1f} ms; {} over 25 ms",
                    sec, double(gens + reals) / sec, gens, reals, gens ? sum_gen / gens : 0.0,
                    reals ? sum_real / reals : 0.0, worst, over25);
        start = t;
        gens = reals = over25 = 0;
        sum_gen = sum_real = worst = 0;
      }
    };
    for (uint32_t g = 0; g < job.gens; ++g) {
      show(job.gen ? *job.gen : st.disp_gen[k][g]->image, job.gen ? job.gen_w : w, job.gen ? job.gen_h : h, job.gen_blit,
           job.interval_gen, true);
      // prototype-nx (2026-12-05): under 30 real the half interval falls
      // between two refreshes and the swap interval rounds it down to one, so the generated frame stayed 16.7 ms and the
      // real one the rest (22 real: 16.7 + 28.8 ms, which reads as 22, not 44). The next image waits here until its
      // share of the real interval (a half at x2, a third at x3) has passed since this one went up, so all share it evenly.
      const uint64_t shown_at = NowNs();
      const uint64_t until = shown_at + uint64_t(std::max(0.0, job.step_ns - 2e6));
      while (NowNs() < until)
        svcSleepThread(int64_t(std::min<uint64_t>(until - NowNs(), 1000000)));
    }
    show(job.real ? *job.real : st.disp_real[k]->image, w, h, job.real_blit, job.interval_real, false);
    if (job.hold) {  // r111: the real image its share too, so the slots' backpressure holds the game at 25 / 20
      const uint64_t until = NowNs() + uint64_t(std::max(0.0, job.step_ns - 2e6));
      while (NowNs() < until)
        svcSleepThread(int64_t(std::min<uint64_t>(until - NowNs(), 1000000)));
    }
    dkQueueSignalFence(st.present_queue, &st.done[k], false);
    dkQueueFlush(st.present_queue);
    {
      std::lock_guard lock(st.mutex);
      st.jobs.pop_front();
      st.busy[k] = false;
      st.done_used[k] = true;
    }
    st.cv.notify_all();
  }
}

void EnsurePresentThread(DkDevice dev) {
  State &st = g_state;
  if (st.present_queue)
    return;
  DkQueueMaker qm;
  dkQueueMakerDefaults(&qm, dev);
  qm.flags = DkQueueFlags_Graphics;
  qm.commandMemorySize = DK_QUEUE_MIN_CMDMEM_SIZE;
  qm.flushThreshold = DK_QUEUE_MIN_CMDMEM_SIZE / 8;
  st.present_queue = dkQueueCreate(&qm);
  if (!st.present_queue)
    Fail("no present queue");
  DkCmdBufMaker m;
  dkCmdBufMakerDefaults(&m, dev);
  st.present_cmd = dkCmdBufCreate(&m);
  st.present_commands = std::make_unique<Block>(dev, 2 * 64 * 1024, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  // The engine's own thread maker (std::thread's detach threw here: run94's crash, 2345-0104).
  banjo::renut_gpu::StartLongLivedThread(&PresentWorker, 64 * 1024);
}

}  // namespace

uint32_t Planned(bool, uint32_t swap_images) {
  const int mode = REXCVAR_GET(renut_lsfg_mode);
  static bool logged = false;
  if (!logged) {
    logged = true;
    REXLOG_INFO("[lsfg] mode {}, {} swap images", mode, swap_images);
  }
  if (mode <= 0 || blur::g_renut_game_menu_open.load(std::memory_order_relaxed)) {
    g_renut_lsfg_hold_fps.store(0, std::memory_order_relaxed);  // port 742
    return 0;
  }
  // pgr4-nx (2026-12-11): the frame cap 40 frames a second or
  // more, or none ("Off": up to the display's 60). "Game" is the game's own 30: no frame generation.
  const int cap = BlurFrameCapNow();
  if (cap > 0 && cap < 40) {
    g_renut_lsfg_hold_fps.store(0, std::memory_order_relaxed);  // port 742
    return 0;
  }
  // Port 750 (blacklight_reswitch's run91): its 2D engine blits into swap images with hardware compression came with
  // the console's hang at the first generated frames: none without ssasr_present_uncompressed.
  if (plume::Deko3DGetOptions().swapchainCompression) {
    static bool said = false;
    if (!said)
      REXLOG_WARN("[lsfg] off: it needs ssasr_present_uncompressed = true (swap images without hardware compression)");
    said = true;
    g_renut_lsfg_hold_fps.store(0, std::memory_order_relaxed);
    return 0;
  }
  return 1u;  // x2 only (the user, 2026-12-05; x3 removed 2026-12-08); r111's modes 2 / 3 are x2 held at 25 / 20
}

bool Active() {
  std::lock_guard lock(g_state.mutex);
  return g_state.active;
}

void Drain() {
  State &st = g_state;
  {
    std::unique_lock lock(st.mutex);
    if (!st.active)
      return;
    st.cv.wait(lock, [&] { return st.jobs.empty() && !st.busy[0] && !st.busy[1]; });
    st.active = false;
  }
  dkQueueWaitIdle(st.present_queue);
  if (st.interval_now != 1 && st.swap && st.swap->swapchain) {
    dkSwapchainSetSwapInterval(st.swap->swapchain, 1);
    st.interval_now = 1;
  }
  if (st.gen)
    st.gen->Reset();
  st.last_ns = 0;
}

// LSFG GPU round: the present thread done with every job, and its queue with their copies (before an image one of its
// jobs may still read is destroyed: a history image shown with renut_lsfg_real_from_history).
void WaitPresentIdle() {
  State &st = g_state;
  if (!st.present_queue)
    return;
  {
    std::unique_lock lock(st.mutex);
    st.cv.wait(lock, [&] { return st.jobs.empty() && !st.busy[0] && !st.busy[1]; });
  }
  dkQueueWaitIdle(st.present_queue);
}

// renut_lsfg_check: 'count' texels of two four-byte read-backs of one format.
struct CheckDiff {
  uint64_t colour = 0, alpha = 0;
};
CheckDiff CompareTexels(const uint8_t *a, const uint8_t *b, size_t count) {
  CheckDiff d;
  if (std::memcmp(a, b, count * 4) == 0)
    return d;
  for (size_t i = 0; i < count; ++i, a += 4, b += 4) {
    d.colour += a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
    d.alpha += a[3] != b[3];
  }
  return d;
}

// renut_lsfg_draw_into_history (the header has the three calls' contracts).
bool HistoryTargets(uint32_t width, uint32_t height, DkImageFormat swap_format) {
  static const bool on = REXCVAR_GET(renut_lsfg_draw_into_history) && REXCVAR_GET(renut_lsfg_real_from_history);
  (void)width;
  if (!on || (swap_format != DkImageFormat_RGBA8_Unorm && swap_format != DkImageFormat_BGRA8_Unorm))
    return false;
  return height <= GeneratorMaxHeight();  // the generator works at the display's size
}
bool DrawIntoHistoryNow() {
  const int ab = banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed);
  return ab != kAbDrawIntoHistory && ab != kAbRealFromHistory;
}
bool DrawIntoSlotNow() {
  static const bool on = REXCVAR_GET(renut_lsfg_draw_into_slot);
  return on && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != kAbDrawIntoSlot;
}
void BeforeDraw(uint32_t index) {
  State &st = g_state;
  for (uint32_t j = 0; j < 2; ++j) {
    if (st.real_from[j] != int(index))
      continue;
    {
      std::unique_lock lock(st.mutex);
      st.cv.wait(lock, [&] { return !st.busy[j]; });
    }
    if (st.queue && st.done_used[j])
      dkQueueWaitFence(st.queue, &st.done[j]);  // the present queue's copy out of the image, before the draws into it
    st.real_from[j] = -1;
  }
}

void SubmitFrame(plume::Deko3DSwapChain *swap, const DkImage &real, const FrameImages &images) {
  State &st = g_state;
  DkDevice dev = swap->device->dk;
  DkQueue queue = swap->device->queue;
  const uint32_t ow = swap->width, oh = swap->height;
  // LSFG GPU round (2026-12-17): the three changes' keys (read once), and the in-run A/B's off half for this frame.
  static const bool waves_key = REXCVAR_GET(renut_lsfg_waves), direct_key = REXCVAR_GET(renut_lsfg_direct_out),
                    history_key = REXCVAR_GET(renut_lsfg_real_from_history);
  static const bool blit_key = REXCVAR_GET(renut_lsfg_blit_copies);
  static const bool scale_key = REXCVAR_GET(renut_lsfg_scale_at_present);
  static const double profile_s = REXCVAR_GET(renut_lsfg_profile), check_s = REXCVAR_GET(renut_lsfg_check);
  static const bool profile_passes = profile_s > 0.0 && REXCVAR_GET(renut_lsfg_profile_passes);
  const int ab = banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed);
  if (!st.cmd) {
    st.device = dev;
    st.queue = queue;
    DkCmdBufMaker m;
    dkCmdBufMakerDefaults(&m, dev);
    st.cmd = dkCmdBufCreate(&m);
    st.commands = std::make_unique<Block>(dev, kSlices * kSliceSize,
                                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    if (profile_s > 0.0) {
      std::lock_guard lock(st.mutex);  // the present thread reads the pointer
      st.prof.block = std::make_unique<Block>(dev, (kSlices * kProfMarks + 2 * 4) * 16,
                                              DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
      std::memset(st.prof.block->cpu(), 0, (kSlices * kProfMarks + 2 * 4) * 16);
    }
  }
  EnsurePresentThread(dev);

  // The slot: the present thread done with it (its copies run before its fence: the GPU waits for that below).
  const uint32_t k = st.next_k++ % 2;
  {
    std::unique_lock lock(st.mutex);
    st.cv.wait(lock, [&] { return !st.busy[k]; });
    st.swap = swap;
    st.active = true;
  }
  st.real_from[k] = -1;  // the slot's last job is done with the image it showed its real frame from
  const DkImageFormat format = swap->textures[0]->format;
  // renut_lsfg_direct_out: the generated frame's display images are RGBA8 (what the chain's last pass stores), and the
  // present thread's copy into a BGRA8 swap image converts. Other swap formats keep the form before.
  const bool plain_swap = format == DkImageFormat_RGBA8_Unorm || format == DkImageFormat_BGRA8_Unorm;
  const DkImageFormat gen_format = direct_key && plain_swap ? DkImageFormat_RGBA8_Unorm : format;
  // The generator's size for this output.
  const uint32_t max_h = GeneratorMaxHeight();
  uint32_t gw = ow, gh = oh;
  if (gh > max_h) {
    gw = (ow * max_h / oh) & ~1u;
    gh = max_h;
  }
  // renut_lsfg_scale_at_present: the generated frame's display images at the generator's size (RGBA8: the 2D engine
  // reads them, and the last pass may write them); the present thread's blit scales.
  const bool at_present = scale_key && gen_format == DkImageFormat_RGBA8_Unorm;
  const uint32_t dgw = at_present ? gw : ow, dgh = at_present ? gh : oh;
  if (!st.disp_gen[k][0] || st.disp_w != ow || st.disp_h != oh || st.disp_format != format ||
      st.disp_gen_format != gen_format || st.disp_gen_w != dgw || st.disp_gen_h != dgh) {
    // Both slots idle here only after a Drain (a new size comes with a swap chain rebuild, which drains first).
    if (st.disp_gen[k][0]) {
      WaitPresentIdle();
      dkQueueWaitIdle(queue);  // and the chain, which may store into the old images (their descriptors are rewritten)
    }
    for (uint32_t j = 0; j < 2; ++j) {
      st.disp_real[j].reset();  // made when a frame's real picture is copied (not at all with real_from_history)
      st.disp_full[j].reset();
      for (uint32_t g = 0; g < kMaxGens; ++g)
        st.disp_gen[j][g] = std::make_unique<OwnImage>(dev, dgw, dgh, gen_format);
    }
    st.disp_format = format;
    st.disp_gen_format = gen_format;
    st.disp_w = ow;
    st.disp_h = oh;
    st.disp_gen_w = dgw;
    st.disp_gen_h = dgh;
    if (st.gen)
      st.gen->SetOutputs(&st.disp_gen[0][0]->image, &st.disp_gen[1][0]->image, dgw, dgh, gen_format);
  }

  // The generator for this output.
  const bool perf = REXCVAR_GET(renut_lsfg_performance);
  const uint32_t flow = uint32_t(REXCVAR_GET(renut_lsfg_flow));
  // The menu's mode at this frame: 1 or 2 generated frames per real one (the menu changes it at once).
  const uint32_t gens_wanted = 1u;  // x2 only (x3 removed 2026-12-08)
  const uint32_t key = (gw << 18) ^ (gh << 4) ^ (perf ? 2u : 0u) ^ (flow << 24) ^ gens_wanted;
  // renut_lsfg_draw_into_history: a generator whose history images were the caller's, which now passes others or
  // none, is made anew (with images of its own, or the new ones below).
  const bool external = images.history[0] && images.history[1];
  const bool history_gone = st.gen && st.gen->ExternalHistory() &&
                            !(external && st.gen->HasHistory(images.history[0], images.history[1]));
  if (st.gen && (history_gone || st.gen->width() != gw || st.gen->height() != gh || st.gen->performance() != perf ||
                 st.gen->flow() != (flow >= 3 ? 4u : flow >= 2 ? 2u : 1u) || st.gen->GeneratedCount() != gens_wanted)) {
    WaitPresentIdle();  // a job may show its real frame from this generator's history image
    dkQueueWaitIdle(queue);
    st.gen.reset();
    st.real_from[0] = st.real_from[1] = -1;
  }
  if (!st.gen && st.failed_key != key) {
    try {
      st.gen = std::make_unique<FrameGen>(dev, gw, gh, flow, perf, gens_wanted);
      st.gen->SetOutputs(&st.disp_gen[0][0]->image, &st.disp_gen[1][0]->image, dgw, dgh, gen_format);
    } catch (const std::exception &e) {
      st.failed_key = key;
      REXLOG_WARN("[lsfg] unavailable: {} (real frames only)", e.what());
    }
    st.history_refused = false;
  }
  if (st.gen && external && !st.gen->ExternalHistory() && !st.history_refused && gw == ow && gh == oh) {
    WaitPresentIdle();  // a job may show from a history image of the generator's own
    dkQueueWaitIdle(queue);
    st.real_from[0] = st.real_from[1] = -1;
    st.history_refused = !st.gen->SetHistory(images.history[0], images.history[1], ow, oh);
    REXLOG_INFO("[lsfg] history images: {}", st.history_refused ? "the generator's own (Renut's were refused)"
                                                                : "Renut's own targets (its picture is drawn into them)");
  }
  // This frame's picture is already in history image images.drawn ('real' is that image, RGBA8, and stays as it is
  // until its turn comes again): shown from there, and where the generator samples that very image, not blitted.
  const bool drawn = images.drawn >= 0;
  const bool in_place = drawn && st.gen && st.gen->ExternalHistory() && &st.gen->History(uint32_t(images.drawn)) == &real;
  if (in_place)
    st.gen->AlignInput(uint32_t(images.drawn));  // (once: the generator's turn and Renut's then stay in step)
  const bool no_blit_in = in_place && st.gen->InputIndex() == uint32_t(images.drawn) % 2u;

  // The real interval (colosia's: an average of the last ones, at most 100 ms each); a gap starts the chain again.
  const uint64_t now = NowNs();
  if (st.last_ns) {
    const double d = std::min(100e6, double(now - st.last_ns));
    if (d >= 250e6 && st.gen)
      st.gen->Reset();
    st.real_ema_ns = st.real_ema_ns > 0 ? st.real_ema_ns * 0.85 + d * 0.15 : d;
  }
  st.last_ns = now;

  // This frame's slice of command memory on Renut's queue.
  const uint32_t i = st.slice++ % kSlices;
  if (st.fence_used[i])
    dkFenceWait(&st.fences[i], -1);
  ProfCollect(i);  // renut_lsfg_profile: the slice's last frame is done, its marks written
  dkCmdBufClear(st.cmd);
  dkCmdBufAddMemory(st.cmd, st.commands->block, i * kSliceSize, kSliceSize);

  // LSFG GPU round: what this frame leaves out. real_from_history needs the generator at the display's size;
  // direct_out needs the display images at the generator's (the same thing unless scale_at_present made them so).
  const bool same_size = st.gen && gw == ow && gh == oh;
  // renut_lsfg_scale_at_present's off half: the form before, a display-sized image scaled into on this queue.
  const bool full_size = st.gen && (dgw != ow || dgh != oh) && ab == kAbScaleAtPresent;
  const uint32_t input = st.gen ? st.gen->InputIndex() : 0u;
  // renut_lsfg_real_from_history: the history image takes this frame's picture anyway (unfiltered at the same size); the
  // present thread shows the real frame from it, and the copy into the slot's own display image is left out.
  const bool from_history = drawn || (history_key && ab != kAbRealFromHistory && same_size && plain_swap);
  // renut_lsfg_draw_into_slot: 'real' is one of Renut's two kept targets (BeforeDraw index images.kept), which stays
  // as it is until its turn comes again: the present thread shows the real frame from it, and it is not copied.
  const bool kept = !from_history && images.kept >= int(kKeptFirst) && images.kept < int(kKeptFirst + 2);
  // renut_lsfg_blit_copies: copies between images of one format and size through the 2D engine's blit.
  const bool blit_copies = blit_key && ab != kAbBlitCopies;
  // How the present thread puts the real frame into its swap image: the blit where the formats differ (an RGBA8
  // history image into BGRA8 swap images), or with blit_copies; else the copy engine.
  const bool real_blit = blit_copies || (from_history && format != DkImageFormat_RGBA8_Unorm);
  static int dumps_left = -1;
  static uint64_t next_dump_ns = 0;
  if (dumps_left < 0) {
    dumps_left = REXCVAR_GET(renut_lsfg_dump);
    next_dump_ns = now + 120000000000ull;  // run96 (user's): every dump fell on the boot screens; the game after 2 min
  }
  const bool want_dump = st.gen && dumps_left > 0 && now >= next_dump_ns;
  // renut_lsfg_direct_out: the last pass stores the generated frame into the slot's display image (a dump reads the
  // generator's own image, so its frame keeps the copy).
  const bool direct = direct_key && ab != kAbDirectOut && st.gen && st.gen->DirectOutputs() && !want_dump && !full_size;
  const bool want_check = check_s > 0.0 && st.gen && !want_dump && (st.next_check_ns == 0 || now >= st.next_check_ns);
  // The check's second part: the image the real frame is shown from, through the present thread's own copy, against
  // the picture (where the two are different images, or the copy is not the plain one).
  const bool check_real = (from_history && !drawn) || kept;

  // The images this frame writes must be done with on the present queue: the slot's (its last job's copies), and the
  // history image, which with real_from_history a job shows its real frame from. That job is this slot's last one as
  // long as slots and history images both alternate (always, but for a generator made anew); any other is waited for.
  uint32_t wait_done = 1u << k;
  if (st.gen && !no_blit_in)
    for (uint32_t j = 0; j < 2; ++j)
      if (st.real_from[j] == int(input)) {
        std::unique_lock lock(st.mutex);
        st.cv.wait(lock, [&] { return !st.busy[j]; });
        st.real_from[j] = -1;
        wait_done |= 1u << j;
      }
  for (uint32_t j = 0; j < 2; ++j)
    if ((wait_done >> j & 1u) && st.done_used[j])
      dkQueueWaitFence(queue, &st.done[j]);  // the present queue copied the slot's last images out
  dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  ProfBegin(i, ProfBin(ab));
  ProfMark(st.cmd, kProfStart);
  if (!from_history && !kept) {
    if (!st.disp_real[k])
      st.disp_real[k] = std::make_unique<OwnImage>(dev, ow, oh, format);
    if (blit_copies)
      Blit(st.cmd, real, ow, oh, st.disp_real[k]->image, ow, oh);
    else
      Copy(st.cmd, real, st.disp_real[k]->image, ow, oh);
    if (st.prof.block) {
      dkCmdBufBarrier(st.cmd, DkBarrier_Primitives, 0);
      ProfMark(st.cmd, kProfRealCopy);
    }
  }
  bool ready = false;
  bool dumping = false, checking = false;
  FrameGen::Options options;
  if (st.gen) {
    if (!no_blit_in)
      Blit(st.cmd, real, ow, oh, st.gen->Input(), gw, gh);
    const uint32_t phase_now = st.gen->Phase();
    options.waves = waves_key && ab != kAbWaves;
    options.direct_slot = direct ? int(k) : -1;
    options.pass_marks = profile_passes;
    st.gen->Begin(st.cmd);
    ProfMark(st.cmd, kProfIn);
    st.gen->Dispatches(st.cmd, phase_now, options);
    st.gen->End(st.cmd);
    ProfMark(st.cmd, kProfChain);
    ready = st.gen->Advance();
    if (ready && want_dump) {
      dumping = true;
      next_dump_ns = now + 10000000000ull;
      if (!st.dump || st.dump_w != gw || st.dump_h != gh) {
        st.dump = std::make_unique<Block>(dev, gw * gh * 12u, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
        st.dump_w = gw;
        st.dump_h = gh;
      }
      const DkImage *images[3] = {&st.gen->History(phase_now + 1), &st.gen->Generated(0), &st.gen->History(phase_now)};
      for (int j = 0; j < 3; ++j) {
        DkImageView v;
        dkImageViewDefaults(&v, images[j]);
        const DkImageRect r{0, 0, 0, gw, gh, 1};
        const DkCopyBuf d{st.dump->gpu() + uint64_t(j) * gw * gh * 4u, gw * 4u, gw * gh * 4u};
        dkCmdBufCopyImageToBuffer(st.cmd, &v, &r, &d, 0);
      }
      dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
      if (dumps_left > 0)
        --dumps_left;
      static int dump_index = 0;
      st.dump_w = gw | (uint32_t(dump_index++) << 24);  // the file's number, kept beside the width
    }
    if (ready && want_check) {
      // renut_lsfg_check: this frame's generated picture as the keys have it, read back; the phase's chain once more as
      // it was before them (the graph's order, the generator's own image), read back too. The chain's only state from
      // frame to frame is in images the second run rewrites with the same texels, so the two must be the same bytes.
      // Then, with real_from_history, the history image put through the present thread's own copy (into the slot's
      // spare display image, which has the swap images' format) against the real picture.
      checking = true;
      st.next_check_ns = now + uint64_t(check_s * 1e9);
      const uint64_t gen_bytes = uint64_t(gw) * gh * 4u, out_bytes = uint64_t(ow) * oh * 4u;
      const uint64_t bytes = 2 * gen_bytes + 2 * out_bytes;
      if (!st.check || st.check_bytes != bytes) {
        st.check = std::make_unique<Block>(dev, uint32_t(bytes), DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
        st.check_bytes = bytes;
      }
      const auto read_back = [&](const DkImage &image, uint32_t w, uint32_t h, uint64_t offset) {
        DkImageView v;
        dkImageViewDefaults(&v, &image);
        const DkImageRect r{0, 0, 0, w, h, 1};
        const DkCopyBuf d{st.check->gpu() + offset, w * 4u, w * h * 4u};
        dkCmdBufCopyImageToBuffer(st.cmd, &v, &r, &d, 0);
      };
      read_back(direct ? st.disp_gen[k][0]->image : st.gen->Generated(0), gw, gh, 0);
      dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
      st.gen->Begin(st.cmd);
      st.gen->Dispatches(st.cmd, phase_now, FrameGen::Options{});
      st.gen->End(st.cmd);
      read_back(st.gen->Generated(0), gw, gh, gen_bytes);
      if (check_real) {  // (a drawn frame's picture exists in the history image alone: nothing to compare)
        if (!st.disp_real[k])
          st.disp_real[k] = std::make_unique<OwnImage>(dev, ow, oh, format);
        const DkImage &shown = kept ? real : st.gen->History(phase_now);
        if (real_blit)
          Blit(st.cmd, shown, ow, oh, st.disp_real[k]->image, ow, oh);
        else
          Copy(st.cmd, shown, st.disp_real[k]->image, ow, oh);
        dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_Image);
        read_back(real, ow, oh, 2 * gen_bytes);
        read_back(st.disp_real[k]->image, ow, oh, 2 * gen_bytes + out_bytes);
      }
      dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    }
    // Without direct_out: the generator's own image into the slot's display image (after a check, the run before
    // the keys left it there).
    if (ready && !direct) {
      if (full_size && !st.disp_full[k])
        st.disp_full[k] = std::make_unique<OwnImage>(dev, ow, oh, gen_format);
      if (full_size)
        Blit(st.cmd, st.gen->Generated(0), gw, gh, st.disp_full[k]->image, ow, oh);
      else
        for (uint32_t g = 0; g < st.gen->GeneratedCount() && g < kMaxGens; ++g)
          Blit(st.cmd, st.gen->Generated(g), gw, gh, st.disp_gen[k][g]->image, dgw, dgh);
    }
  }
  dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  ProfMark(st.cmd, kProfOut);
  if (st.prof.block && (dumping || checking))
    st.prof.skip[i] = true;  // the read-backs' time is not the frame's
  Submit(queue, st.cmd);
  dkQueueSignalFence(queue, &st.ready[k], true);
  dkQueueSignalFence(queue, &st.fences[i], false);
  st.fence_used[i] = true;
  dkQueueFlush(queue);
  if (dumping) {
    dkQueueWaitIdle(queue);
    const uint32_t index = st.dump_w >> 24;
    st.dump_w &= 0xFFFFFFu;
    armDCacheFlush(st.dump->cpu(), size_t(gw) * gh * 12u);
    const std::string dump_folder = PortFolder() + "/lsfgdump";
    mkdir(dump_folder.c_str(), 0777);
    const std::string path = dump_folder + "/d" + std::to_string(index) + ".rgba";
    if (FILE *f = std::fopen(path.c_str(), "wb")) {
      const uint32_t wh[2] = {gw, gh};
      std::fwrite(wh, sizeof(wh), 1, f);
      std::fwrite(st.dump->cpu(), 1, size_t(gw) * gh * 12u, f);
      std::fclose(f);
    }
    REXLOG_INFO("[lsfg] dump {} written (previous real, generated, new real; {}x{})", path, gw, gh);
  }
  if (checking) {
    dkQueueWaitIdle(queue);
    armDCacheFlush(st.check->cpu(), size_t(st.check_bytes));
    const auto *bytes = static_cast<const uint8_t *>(st.check->cpu());
    const size_t gen_texels = size_t(gw) * gh, out_texels = size_t(ow) * oh;
    const CheckDiff gen_diff = CompareTexels(bytes, bytes + gen_texels * 4, gen_texels);
    CheckDiff real_diff;
    if (check_real)
      real_diff = CompareTexels(bytes + gen_texels * 8, bytes + gen_texels * 8 + out_texels * 4, out_texels);
    // A picture of one value says nothing: the generated frame's bytes are summed for the line too.
    uint64_t sum = 0;
    for (size_t b = 0; b < gen_texels * 4; b += 4)
      sum += bytes[b] + bytes[b + 1] + bytes[b + 2];
    const bool same = !gen_diff.colour && !gen_diff.alpha && !real_diff.colour && !real_diff.alpha;
    ++st.checks;
    st.check_failures += !same;
    const std::string forms = fmt::format("waves {}, direct out {}, real from history {}, drawn into history {}, kept "
                                          "target {}, blit copies {}", options.waves && st.gen->HasWaves(), direct,
                                          from_history, no_blit_in, kept, blit_copies);
    if (same)
      REXLOG_INFO("[lsfg check] {}: the generated frame is the same bytes as the graph's order gives ({}x{}, mean level "
                  "{:.1f}){}; {} checks, {} different",
                  forms, gw, gh, double(sum) / double(gen_texels * 3),
                  check_real ? ", and the image shown, through the present thread's own copy, is the real picture" : "",
                  st.checks, st.check_failures);
    else
      REXLOG_WARN("[lsfg check] DIFFERENT ({}): the generated frame {} texels by colour, {} by alpha of {}; the history "
                  "image shown against the real picture {} by colour, {} by alpha of {}; {} checks, {} different",
                  forms, gen_diff.colour, gen_diff.alpha, gen_texels, real_diff.colour, real_diff.alpha,
                  check_real ? out_texels : size_t(0), st.checks, st.check_failures);
  }

  // The job: colosia's intervals on a 60 Hz display.
  constexpr double kRefreshNs = 1e9 / 60.0;
  Job job;
  job.k = k;
  job.gens = ready ? std::min(st.gen->GeneratedCount(), kMaxGens) : 0u;
  job.interval_real = 1;
  // r111: modes 2 / 3 hold the real frames at 25 / 20 (40 / 50 ms a pair); mode 1 as before (the refreshes hold 30).
  const int mode_now = REXCVAR_GET(renut_lsfg_mode);
  const double hold_ns = mode_now == 2 ? 1e9 / 25.0 : mode_now == 3 ? 1e9 / 20.0 : 0.0;
  static const bool low_latency = REXCVAR_GET(renut_lsfg_low_latency);  // port 742
  const bool held = hold_ns > 0 && st.gen != nullptr;
  const int hold_fps = mode_now == 1 ? 30 : mode_now == 2 ? 25 : mode_now == 3 ? 20 : 0;  // port 750: 30 x2 too
  g_renut_lsfg_hold_fps.store(low_latency && st.gen ? hold_fps : 0, std::memory_order_relaxed);
  job.hold = held && !low_latency;
  job.step_ns = std::max(st.real_ema_ns, hold_ns) / double(job.gens + 1);
  // LSFG GPU round: what the present thread shows the real frame from, and which of its copies convert.
  job.real = drawn || kept ? &real : from_history ? &st.gen->History(input) : &st.disp_real[k]->image;
  job.real_blit = real_blit;
  job.gen_blit = gen_format != format || blit_copies;
  job.gen = full_size ? &st.disp_full[k]->image : &st.disp_gen[k][0]->image;
  job.gen_w = full_size ? ow : dgw;
  job.gen_h = full_size ? oh : dgh;
  job.bin = ProfBin(ab);
  if (from_history)
    st.real_from[k] = drawn ? images.drawn : int(input);
  else if (kept)
    st.real_from[k] = images.kept;
  job.interval_gen = std::clamp(int(job.step_ns / kRefreshNs), 1, 4);  // down: the wait below does the rest
  {
    std::lock_guard lock(st.mutex);
    st.busy[k] = true;
    st.jobs.push_back(job);
  }
  st.cv.notify_all();
  ++st.real;
  st.shown += job.gens + 1;
  if (!st.report_ns)
    st.report_ns = now;
  if (now - st.report_ns >= 10000000000ull) {
    const double sec = double(now - st.report_ns) / 1e9;
    REXLOG_INFO("[lsfg] last {:.0f} s: {:.1f} real fps, {:.1f} shown (generated frame interval {})", sec,
                double(st.real) / sec, double(st.shown) / sec, job.interval_gen);
    st.real = st.shown = 0;
    st.report_ns = now;
  }
  if (st.prof.block) {  // renut_lsfg_profile
    if (!st.prof.report_ns)
      st.prof.report_ns = now;
    if (double(now - st.prof.report_ns) >= profile_s * 1e9)
      ProfReportLines(now);
  }
}

}  // namespace renut::gpu::lsfg_present
