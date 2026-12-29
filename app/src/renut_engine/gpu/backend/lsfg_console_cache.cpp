// Port 1120: see lsfg_console_cache.h.
#include "renut_engine/gpu/backend/lsfg_console_cache.h"

#include "lsfg_prepare.h"
#include "renut_engine/gpu/backend/lsfg_status.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"

#include <lsfg/common/cache_store.hpp>
#include <plume_deko3d.h>
#include <rex/logging.h>
#include <switch.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <mutex>
#include <new>
#include <optional>
#include <utility>

namespace renut::gpu::lsfg_console_cache {
namespace {

using lsfg_status::CachePhase;

std::mutex g_mutex;
std::condition_variable g_cv;
std::optional<Request> g_next;  // under g_mutex, as the next two
bool g_running = false;
bool g_failed[2] = {false, false};  // [performance]: this run of the game could not make it (a DLL was there)
std::atomic<bool> g_cancel{false};  // Stop was called: nothing starts again

// The most the uam compile of one of these shaders takes, over what the game's own compiles do (measured with the PC tool on
// the chain's largest: 73 MB for the quality network, 24 for the performance one), and the DLL's bytes. Mesa ends the
// process where malloc gives it nothing, so with less room than that in the heap the console makes no cache.
constexpr uint64_t kRoomQuality = 112u << 20, kRoomPerformance = 56u << 20;

bool Exists(const std::string &path) {
  struct stat st {};
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool ReadFile(const std::string &path, std::vector<uint8_t> &out, std::string &error) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) {
    error = "Lossless.dll does not open";
    return false;
  }
  long size = 0;
  if (std::fseek(f, 0, SEEK_END) == 0)
    size = std::ftell(f);
  bool ok = false;
  if (size < long(lsfg_prepare::kMinDllBytes) || size > long(lsfg_prepare::kMaxDllBytes)) {
    error = "not a Lossless.dll by its size";
  } else if (std::fseek(f, 0, SEEK_SET) == 0) {
    out.resize(size_t(size));
    ok = true;
    for (size_t at = 0; ok && at < out.size();) {  // in pieces: Stop does not wait for all of it
      const size_t piece = std::min<size_t>(out.size() - at, 1u << 20);
      ok = !g_cancel.load(std::memory_order_relaxed) && std::fread(out.data() + at, 1, piece, f) == piece;
      at += piece;
    }
    if (!ok)
      error = "Lossless.dll does not read";
  }
  std::fclose(f);
  return ok;
}

// 'sdmc:/a/b/c': a, a/b and a/b/c made where they are missing.
void MakeDirectories(const std::string &path) {
  size_t at = path.find(":/");
  at = at == std::string::npos ? 1 : at + 2;
  while ((at = path.find('/', at)) != std::string::npos) {
    (void)::mkdir(path.substr(0, at).c_str(), 0777);
    ++at;
  }
  (void)::mkdir(path.c_str(), 0777);
}

// Every way out sets the menu's status.
[[gnu::cold]] void Make(const Request &request) {
  lsfg_status::SetCache(CachePhase::kLooking);
  for (const std::string &directory : request.cache_directories) {
    ::lsfg::cache::Loaded loaded;
    if (Exists(directory + "/manifest.bin") && ::lsfg::succeeded(::lsfg::cache::read(directory, loaded))) {
      lsfg_status::SetCache(CachePhase::kReady);
      if (request.ready)
        request.ready(request.performance);
      return;
    }
  }
  const Request::Place *place = nullptr;
  for (const Request::Place &p : request.places)
    if (!place && Exists(p.dll))
      place = &p;
  if (!place) {
    lsfg_status::SetCache(CachePhase::kNoDll);
    return;
  }
  const auto fail = [&](const std::string &why) {
    if (g_cancel.load(std::memory_order_relaxed))
      return;
    {
      std::lock_guard lock(g_mutex);
      g_failed[request.performance] = true;
    }
    REXLOG_WARN("[lsfg] no shader cache from {}: {}", place->dll, why);
    lsfg_status::SetCache(CachePhase::kFailed, 0, 0, why.substr(0, 96));
  };
  if (plume::Deko3DHeapRoom() < (request.performance ? kRoomPerformance : kRoomQuality))
    return fail("not enough free memory (the web installer makes it too)");

  const uint64_t t0 = armGetSystemTick();
  std::string error;
  lsfg_prepare::Source source;
  {
    std::vector<uint8_t> dll;
    if (!ReadFile(place->dll, dll, error) || !lsfg_prepare::Extract(dll, request.performance, source, error))
      return fail(error);
  }
  const uint32_t total = uint32_t(source.modules.size());
  REXLOG_INFO("[lsfg] shader cache: making {} shaders ({}, {}) from {} into {}", total,
              request.performance ? "performance" : "quality", source.from_dxbc ? "DXBC" : "SPIR-V", place->dll,
              place->directory);
  lsfg_status::SetCache(CachePhase::kMaking, 0, total);
  lsfg_prepare::Hooks hooks;
  hooks.cancel = &g_cancel;
  hooks.compile = [&request](const std::string &glsl, std::vector<uint8_t> &dksh, std::string &log) {
    // While the game runs, within the compiler's share of its core and after the game's own variants; in the menu, at once.
    const bool rests = !(request.in_menu && request.in_menu());
    return plume::Deko3DCompileCompute(glsl, dksh, log, rests, &g_cancel);
  };
  hooks.progress = [](uint32_t done, uint32_t all, const std::string &) {
    lsfg_status::SetCache(CachePhase::kMaking, done, all);
  };
  ::lsfg::prepare::Result result;
  if (!lsfg_prepare::Compile(source, hooks, result, error))
    return fail(error);
  MakeDirectories(place->directory);
  // The modules, then the manifest under another name, renamed: a cache is there whole or not at all.
  if (const auto code = ::lsfg::cache::write(place->directory, result.contents); !::lsfg::succeeded(code))
    return fail("cannot write " + place->directory + " (" + std::string(::lsfg::error_name(code)) + ")");
  (void)fsdevCommitDevice("sdmc");
  ::lsfg::cache::Loaded loaded;
  if (const auto code = ::lsfg::cache::read(place->directory, loaded); !::lsfg::succeeded(code))
    return fail("the cache does not read back (" + std::string(::lsfg::error_name(code)) + ")");
  REXLOG_INFO("[lsfg] shader cache: {} shaders in {:.1f} s, in {}", total,
              double(armTicksToNs(armGetSystemTick() - t0)) / 1e9, place->directory);
  lsfg_status::SetCache(CachePhase::kReady);
  if (request.ready)
    request.ready(request.performance);
}

[[gnu::cold]] void Worker() {
  banjo::renut_gpu::NameHostThread("lsfg cache");
  (void)svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);  // the lowest an application may have
  std::unique_lock lock(g_mutex);
  while (g_next && !g_cancel.load(std::memory_order_relaxed)) {
    const Request request = std::move(*g_next);
    g_next.reset();
    lock.unlock();
    try {
      Make(request);
    } catch (const std::bad_alloc &) {
      REXLOG_WARN("[lsfg] shader cache: out of memory");
      lsfg_status::SetCache(CachePhase::kFailed, 0, 0, "not enough free memory (the web installer makes it too)");
    } catch (const std::exception &e) {
      REXLOG_WARN("[lsfg] shader cache: {}", e.what());
      lsfg_status::SetCache(CachePhase::kFailed, 0, 0, "it could not be made");
    }
    lock.lock();
  }
  g_running = false;
  g_cv.notify_all();
}

}  // namespace

[[gnu::cold]] void Start(Request request) {
  std::lock_guard lock(g_mutex);
  if (g_cancel.load(std::memory_order_relaxed))
    return;
  if (request.asked)
    g_failed[request.performance] = false;
  if (g_failed[request.performance])
    return;  // once is enough: a compile that failed fails again
  g_next = std::move(request);
  if (g_running)
    return;  // the thread takes it next
  // SPIRV-Cross and the DXBC converter recurse; uam itself has the device's thread.
  g_running = banjo::renut_gpu::StartLongLivedThread(&Worker, 1024 * 1024, /*optional=*/true);
  if (!g_running) {
    g_next.reset();
    lsfg_status::SetCache(CachePhase::kFailed, 0, 0, "no thread for it");
  }
}

[[gnu::cold]] void Stop() {
  g_cancel.store(true, std::memory_order_relaxed);
  std::unique_lock lock(g_mutex);
  g_next.reset();
  if (!g_cv.wait_for(lock, std::chrono::seconds(1), [] { return !g_running; }))
    REXLOG_WARN("[lsfg] shader cache: its thread still works after 1 s");
}

}  // namespace renut::gpu::lsfg_console_cache
