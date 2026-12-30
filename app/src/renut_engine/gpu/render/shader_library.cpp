/**
 * @file    gpu/render/shader_library.cpp
 */
#include "renut_engine/gpu/render/shader_library.h"

#include <algorithm>
#include <rex/cold_sort.h>  // port 1499
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <smolv.h>
#include <xxhash.h>
#include <zstd.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_deko3d.h"  // banjo-nx (2026-10-17): the deko3d back end's GLSL package
#endif

REXCVAR_DEFINE_STRING(renut_shader_capture_dir, "shader_capture", "Nuts&Bolts/Graphics",
                      "Where shaders missing from the shader cache are written; the next build "
                      "recompiles them into the cache");

namespace renut::gpu {

namespace {

struct DecompressedCache {
  std::once_flag once;
  std::vector<uint8_t> bytes;
};

DecompressedCache g_spirv;
#if defined(_WIN32)
DecompressedCache g_dxil;
#endif
std::atomic<uint64_t> g_decompressed_bytes{0};  // ShaderCacheHostBytes

const uint8_t *Decompress(DecompressedCache &cache, const uint8_t *compressed,
                          size_t compressed_size, size_t decompressed_size, const char *name) {
  std::call_once(cache.once, [&] {
    cache.bytes.resize(decompressed_size);
    const size_t n = ZSTD_decompress(cache.bytes.data(), decompressed_size, compressed,
                                     compressed_size);
    if (ZSTD_isError(n) || n != decompressed_size) {
      RGPU_ERROR("{} shader cache decompression failed", name);
      cache.bytes.clear();
      cache.bytes.shrink_to_fit();
    }
    g_decompressed_bytes.fetch_add(cache.bytes.capacity(), std::memory_order_relaxed);
  });
  return cache.bytes.empty() ? nullptr : cache.bytes.data();
}

std::mutex g_capture_mutex;
std::unordered_set<uint64_t> g_captured;  // CaptureMissingShader

// banjo-nx (2026-10-22): the table FindShaderEntry searches.
struct ShaderTable {
  std::once_flag once;
  const ShaderCacheEntry *entries = nullptr;
  size_t count = 0;
  std::vector<ShaderCacheEntry> merged_entries;
  std::vector<ShaderVertexInput> merged_inputs;
  std::vector<ShaderLiteral> merged_literals;
};
ShaderTable g_table;

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-19): the same shader has another XXH3 on each disc. A 0x0E container holds two words the compiler
// never initialised (defs + 20, in front of the first literal, and info + 20: container_0e.h reads neither), and each
// disc was built with other leftovers there: 8 of the German and the Italian disc's 149, 88 of the Chinese one's. With
// the library made from the Spanish disc they were "not in the shader cache" (the exposure's were among them: the
// picture burnt white), and whatever goes by a shader's key (the picture options' passes, the variants made ahead)
// missed them. Such a container takes the key of the Spanish disc's one. tools/nfsmw_shader_aliases.py writes the table.
struct ShaderAlias {
  uint64_t clean, key;
};
#include "nfsmw_motor/shader_aliases.inc"

uint64_t SpanishShaderKey(const uint8_t *c, size_t size, uint64_t hash) {
  if (size < 0x18 || c[0] != 0x10 || c[1] != 0x2A || c[2] != 0x0E)
    return hash;
  if (std::binary_search(std::begin(kShaderKeys), std::end(kShaderKeys), hash))
    return hash;
  const auto word = [c](size_t at) {
    return (size_t(c[at]) << 24) | (size_t(c[at + 1]) << 16) | (size_t(c[at + 2]) << 8) | size_t(c[at + 3]);
  };
  const size_t virt = word(4), defs = word(12), info = word(20);
  const size_t skip[2] = {defs ? defs + 20 : size, info ? info + 20 : size};
  uint64_t clean = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < size; ++i) {
    uint8_t byte = c[i];
    for (const size_t at : skip)
      if (at + 4 <= virt && i >= at && i < at + 4)
        byte = 0;
    clean = (clean ^ byte) * 0x100000001B3ull;
  }
  const auto it = std::lower_bound(std::begin(kShaderAliases), std::end(kShaderAliases), clean,
                                   [](const ShaderAlias &a, uint64_t h) { return a.clean < h; });
  return it != std::end(kShaderAliases) && it->clean == clean ? it->key : hash;
}
#endif

ShaderTable &Table() {
  std::call_once(g_table.once, [] {
    ShaderTable &t = g_table;
    t.entries = g_shaderCacheEntries;
    t.count = g_shaderCacheEntryCount;
#if defined(PLUME_DEKO3D)
    // Not IsDeko3D(): the pipeline list can look shaders up before the device is made (and the Switch build has only
    // the deko3d back end).
    if (!banjo::renut_gpu::deko3d::InstalledShaderTable(t.merged_entries, t.merged_inputs, t.merged_literals))
      return;
    // The installer's shaders, then the build's own for those its package lacks (the ones the game makes at runtime,
    // which no installer finds in the game's files), their inputs and literals after the package's.
    const size_t installed = t.merged_entries.size();
    for (size_t i = 0; i < g_shaderCacheEntryCount; ++i) {
      ShaderCacheEntry e = g_shaderCacheEntries[i];
      const auto begin = t.merged_entries.begin(), end = begin + installed;
      const auto it = std::lower_bound(begin, end, e.hash,
                                       [](const ShaderCacheEntry &a, uint64_t h) { return a.hash < h; });
      if (it != end && it->hash == e.hash)
        continue;
      const uint32_t inputs = uint32_t(t.merged_inputs.size()), literals = uint32_t(t.merged_literals.size());
      t.merged_inputs.insert(t.merged_inputs.end(), g_shaderVertexInputs + e.vertexInputOffset,
                             g_shaderVertexInputs + e.vertexInputOffset + e.vertexInputCount);
      t.merged_literals.insert(t.merged_literals.end(), g_shaderLiterals + e.literalOffset,
                               g_shaderLiterals + e.literalOffset + e.literalCount);
      e.vertexInputOffset = inputs;
      e.literalOffset = literals;
      t.merged_entries.push_back(e);
    }
    const size_t own = t.merged_entries.size() - installed;
    rex::ColdSort(t.merged_entries.begin(), t.merged_entries.end(),
              [](const ShaderCacheEntry &a, const ShaderCacheEntry &b) { return a.hash < b.hash; });
    t.entries = t.merged_entries.data();
    t.count = t.merged_entries.size();
    g_activeShaderVertexInputs = t.merged_inputs.data();
    g_activeShaderLiterals = t.merged_literals.data();
    RGPU_INFO("Shader table: {} shaders from the installed package, {} of this build's own", installed, own);
#endif
  });
  return g_table;
}

} // namespace

const ShaderVertexInput *g_activeShaderVertexInputs = g_shaderVertexInputs;
const ShaderLiteral *g_activeShaderLiterals = g_shaderLiterals;

uint64_t HashShaderContainer(const uint8_t *container) {
  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  const size_t size = size_t(u32(header->virtualSize)) + u32(header->physicalSize);
  const uint64_t hash = XXH3_64bits(container, size);
#if defined(NFSMW_MOTOR_BASE)
  // Its own key when the installed package has only that one (made from this disc, with no aliases).
  const uint64_t key = SpanishShaderKey(container, size, hash);
  if (key != hash && FindShaderEntry(key))
    return key;
#endif
  return hash;
}

const ShaderCacheEntry *FindShaderEntry(uint64_t hash) {
  if (g_shaderCacheLayout != kShaderCacheLayout) {
    static bool logged = false;
    if (!logged) {
      RGPU_ERROR("Shader cache layout {} does not match the renderer's {}; rebuild it",
                 g_shaderCacheLayout, kShaderCacheLayout);
      logged = true;
    }
    return nullptr;
  }
  const ShaderTable &table = Table();
  const ShaderCacheEntry *begin = table.entries;
  const ShaderCacheEntry *end = begin + table.count;
  const ShaderCacheEntry *it = std::lower_bound(
      begin, end, hash, [](const ShaderCacheEntry &e, uint64_t h) { return e.hash < h; });
  return (it != end && it->hash == hash) ? it : nullptr;
}

void ShaderBoolSpecMask(const ShaderCacheEntry &entry, uint32_t mask[8]) {
  std::fill(mask, mask + 8, 0u);
#if defined(PLUME_DEKO3D)
  // banjo-nx: the GLSL package lists them (the SPIR-V cache need not be unpacked for deko3d).
  if (IsDeko3D()) {
    banjo::renut_gpu::deko3d::BoolSpecMask(entry.hash, mask);
    return;
  }
#endif
  if (!IsVulkan() || entry.spirvSize == 0)
    return;
  const uint8_t *cache = Decompress(g_spirv, g_compressedSpirvCache, g_spirvCacheCompressedSize,
                                    g_spirvCacheDecompressedSize, "SPIR-V");
  if (!cache)
    return;
  const uint8_t *smol = cache + entry.spirvOffset;
  std::vector<uint8_t> spirv(smolv::GetDecodedBufferSize(smol, entry.spirvSize));
  if (spirv.size() < 20 || !smolv::Decode(smol, entry.spirvSize, spirv.data(), spirv.size()))
    return;
  // After the five header words, each instruction's first word is (word count << 16) | opcode. OpDecorate (71):
  // target, decoration, literals; SpecId is decoration 1.
  const auto *words = reinterpret_cast<const uint32_t *>(spirv.data());
  const size_t count = spirv.size() / 4;
  for (size_t i = 5; i < count;) {
    const uint32_t length = words[i] >> 16, opcode = words[i] & 0xFFFF;
    if (length == 0)
      break;
    if (opcode == 71 && length >= 4 && i + 3 < count && words[i + 2] == 1) {
      const uint32_t id = words[i + 3];
      if (id >= 1000 && id < 1256)
        mask[(id - 1000) / 32] |= 1u << ((id - 1000) % 32);
    }
    i += length;
  }
}

std::unique_ptr<plume::RenderShader> CreateCachedShader(plume::RenderDevice *device,
                                                        const ShaderCacheEntry &entry) {
  if (!device)
    return nullptr;

#if defined(PLUME_DEKO3D)
  // banjo-nx (2026-10-17): the deko3d back end's GLSL for uam, from the package in the NRO.
  if (IsDeko3D())
    return banjo::renut_gpu::deko3d::CreateGameShader(device, entry.hash);
#endif

  if (IsVulkan()) {
    const uint8_t *cache = Decompress(g_spirv, g_compressedSpirvCache, g_spirvCacheCompressedSize,
                                      g_spirvCacheDecompressedSize, "SPIR-V");
    if (!cache || entry.spirvSize == 0)
      return nullptr;
    const uint8_t *smol = cache + entry.spirvOffset;
    std::vector<uint8_t> spirv(smolv::GetDecodedBufferSize(smol, entry.spirvSize));
    if (spirv.empty() || !smolv::Decode(smol, entry.spirvSize, spirv.data(), spirv.size())) {
      RGPU_ERROR("SPIR-V decode failed for shader {:016X}", entry.hash);
      return nullptr;
    }
    return device->createShader(spirv.data(), spirv.size(), "main",
                                plume::RenderShaderFormat::SPIRV);
  }

#if defined(_WIN32)
  const uint8_t *cache = Decompress(g_dxil, g_compressedDxilCache, g_dxilCacheCompressedSize,
                                    g_dxilCacheDecompressedSize, "DXIL");
  if (!cache || entry.dxilSize == 0)
    return nullptr;
  return device->createShader(cache + entry.dxilOffset, entry.dxilSize, "main",
                              plume::RenderShaderFormat::DXIL);
#else
  return nullptr;
#endif
}

uint64_t ShaderCacheHostBytes() {
  return g_decompressed_bytes.load(std::memory_order_relaxed);
}

// Port 1087 (BAO-NX, 2026-12-26; reworked): a missing shader an earlier run saved already is not written again. The
// captures were only kept apart within a run, and each one creates a file on the SD card (about 30 ms) on the thread that
// loads the shader: 560 missing shaders cost a level load 16 s of writes in every run. The peer listed the folder once and
// took every name for a whole file; here the file must have the container's size, so one cut short by a crash is written
// again, and nothing is listed (a folder of thousands).
REXCVAR_DEFINE_BOOL(renut_shader_capture_keep, true, "Nuts&Bolts/Graphics",
                    "A shader missing from the shader cache that an earlier run captured already (a file of its name and "
                    "size in renut_shader_capture_dir) is not written again. false: written once every run");

void CaptureMissingShader(const uint8_t *container, bool pixel_shader, uint64_t hash) {
  std::lock_guard lock(g_capture_mutex);
  if (!g_captured.insert(hash).second)
    return;

  const auto *header = reinterpret_cast<const d3d::ShaderContainer *>(container);
  const size_t size = size_t(u32(header->virtualSize)) + u32(header->physicalSize);
  // banjo-nx: next to the executable (on the Switch, the NRO's folder), not the working directory.
  const std::filesystem::path dir = banjo::renut_gpu::NextToExecutable(REXCVAR_GET(renut_shader_capture_dir));
  const std::filesystem::path path =
      dir / fmt::format("{}_{:016x}.bin", pixel_shader ? "ps" : "vs", hash);

  std::error_code ec;
  if (REXCVAR_GET(renut_shader_capture_keep)) {  // port 1087
    if (const auto saved = std::filesystem::file_size(path, ec); !ec && size != 0 && saved == size) {
      RGPU_WARN("Shader {:016X} is not in the shader cache: an earlier run captured it to {}, the next build adds it",
                hash, path.string());
      return;
    }
    ec.clear();
  }
  std::filesystem::create_directories(dir, ec);
  std::ofstream out(path, std::ios::binary);
  if (out)
    out.write(reinterpret_cast<const char *>(container), std::streamsize(size));
  if (!out) {
    RGPU_WARN("Shader {:016X} is not in the shader cache and could not be captured to {}", hash,
              path.string());
    return;
  }
  RGPU_WARN("Shader {:016X} is not in the shader cache: captured to {}, the next build adds it",
            hash, path.string());
}

} // namespace renut::gpu
