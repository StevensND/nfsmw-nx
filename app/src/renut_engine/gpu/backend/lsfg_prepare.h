// Port 1120 (nfsmw-nx's preparation on the console, as spacemarine-nx, evil_within-nx, dmc_devil-nx and mw3-nx carry it,
// 2026-12-26; GPL-3.0-or-later like lsfg-deko3d): LSFG's shader cache made from the player's own Lossless.dll, the same files
// the web installer makes: the DLL's compute shaders (SPIR-V, or DXBC from 3.3.0 on) to GLSL to DKSH, and the manifest.
// Neither the DLL nor anything made from it is ever part of this repository or of a release.
//
// No console call in here: the compiler, the progress and the cancel flag are the caller's (lsfg_present.cpp; the tests give
// their own). Two steps, so that the DLL's bytes can be given back before the compiles, the long part.
#pragma once

#include <lsfg/common/cache_store.hpp>
#include <lsfg/common/prepare.hpp>
#include <lsfg/common/shader_set.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace lsfg_prepare {

// Lossless.dll is about 7.5 MB; anything far from that is another file.
constexpr uint64_t kMinDllBytes = 64u << 10;
constexpr uint64_t kMaxDllBytes = 64u << 20;

// The chain's shaders, copied out of the DLL.
struct Source {
  struct Module {
    std::string name;
    uint32_t block_index = 0;
    uint32_t resource_id = 0;
    std::vector<uint8_t> spirv;
  };
  std::vector<Module> modules;
  ::lsfg::shaders::ShaderSet set;
  ::lsfg::Digest dll_hash{};
  uint64_t dll_size = 0;
  bool performance = true;
  bool from_dxbc = false;
};

struct Hooks {
  // A compute shader's GLSL to its DKSH, with every banjo-nx pass of uam off: false with the reason in 'log'.
  std::function<bool(const std::string &glsl, std::vector<uint8_t> &dksh, std::string &log)> compile;
  const std::atomic<bool> *cancel = nullptr;                                        // looked at between the modules
  std::function<void(uint32_t done, uint32_t total, const std::string &name)> progress;  // after each module
};

// Both: false with the reason in 'error' (a few words for the menu and the log).
bool Extract(std::span<const uint8_t> dll, bool performance, Source &out, std::string &error);
// 'out.contents' points into 'out.modules': write it (lsfg::cache::write) while 'out' is alive and where it is.
bool Compile(const Source &source, const Hooks &hooks, ::lsfg::prepare::Result &out, std::string &error);

}  // namespace lsfg_prepare
