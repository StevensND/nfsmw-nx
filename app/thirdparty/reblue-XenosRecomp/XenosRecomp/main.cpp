#include "shader.h"
#include "container_0e.h"  // kameo-nx / feedingfrenzy-nx: version 0x0E containers
#include "container_10.h"  // culdcept-nx: version 0x10 containers (XDK 2.0.3424)
#include "shader_recompiler.h"
#include "dxc_compiler.h"
#ifdef RENUT_RECOMP
#include "renut_quad_gradients.h"  // port 1149
#include "banjo_pred_select.h"
#include "banjo_bool_spec.h"
#include <atomic>
#include <cstdlib>  // port 194: getenv
// banjo-nx: rewritten shaders (BANJO_HLSL_OVERRIDE) that fell back to their own text.
static std::atomic<size_t> banjoOverrideFallbacks{0};
static std::atomic<size_t> banjoKillShaders{0}, banjoDepthShaders{0};  // banjo-nx (banjo_gpu_depth_only)
static std::atomic<size_t> indexedLiteralShaders{0};  // vivapinata-nx: shaders reading a literal array of their own through a0 or aL
#endif

#include <mutex>
#include <thread>  // port 1768
#include <vector>

static std::unique_ptr<uint8_t[]> readAllBytes(const char* filePath, size_t& fileSize)
{
    FILE* file = fopen(filePath, "rb");
    fseek(file, 0, SEEK_END);
    fileSize = ftell(file);
    fseek(file, 0, SEEK_SET);
    auto data = std::make_unique<uint8_t[]>(fileSize);
    fread(data.get(), 1, fileSize, file);
    fclose(file);
    return data;
}

static void writeAllBytes(const char* filePath, const void* data, size_t dataSize)
{
    FILE* file = fopen(filePath, "wb");
    if (!file)  // port 1160 (dmc4-nx through clos2-nx, 2026-12-26): a file that cannot be made ended the program at a null FILE*
    {
        fprintf(stderr, "XenosRecomp: cannot write %s\n", filePath);
        return;
    }
    fwrite(data, 1, dataSize, file);
    fclose(file);
}

struct RecompiledShader
{
    uint8_t* data = nullptr;
    IDxcBlob* dxil = nullptr;
    std::vector<uint8_t> spirv;
    uint32_t specConstantsMask = 0;
#ifdef RENUT_RECOMP
    uint32_t vertexFetchMemoryMask = 0;
    uint32_t textureFetchMask = 0;
    uint32_t memExportConstants[8] = {};
    uint32_t floatConstants[8] = {};
    uint32_t shaderFlags = 0;  // banjo-nx (banjo_gpu_depth_only): ShaderRecompiler::shaderFlags
    std::vector<std::array<uint32_t, 5>> cbufLiterals;  // banjo-nx (banjo_gpu_literals_cbuf)
    std::vector<ShaderRecompiler::VertexInput> vertexInputs;
    // The file (and container index) the shader came from, naming its HLSL dump.
    std::string sourceName;
#endif
};

// Per-shader recompile failures, collected from the parallel loop and reported before exit.
struct ShaderFailure
{
    XXH64_hash_t hash;
    std::string reason;
};

static std::mutex g_failureMutex;
static std::vector<ShaderFailure> g_failures;

int main(int argc, char** argv)
{
#ifndef XENOS_RECOMP_INPUT
    if (argc < 4)
    {
#ifdef RENUT_RECOMP
        printf("Usage: XenosRecomp [input path] [output path] [shader common header file path] [optional: HLSL dump dir]");
#else
        printf("Usage: XenosRecomp [input path] [output path] [shader common header file path]");
#endif
        return 0;
    }
#endif

    const char* input =
#ifdef XENOS_RECOMP_INPUT 
        XENOS_RECOMP_INPUT
#else
        argv[1]
#endif
    ;

    const char* output =
#ifdef XENOS_RECOMP_OUTPUT 
        XENOS_RECOMP_OUTPUT
#else
        argv[2]
#endif
        ;
    
    const char* includeInput =
#ifdef XENOS_RECOMP_INCLUDE_INPUT
        XENOS_RECOMP_INCLUDE_INPUT
#else
        argv[3]
#endif
        ;

#ifdef RENUT_RECOMP
    std::string hlslDumpDir;
    if (argc > 4)
        hlslDumpDir = argv[4];
    else if (const char* env = std::getenv("XENOS_RECOMP_HLSL_DUMP"))
        hlslDumpDir = env;
#endif

    size_t includeSize = 0;
    auto includeData = readAllBytes(includeInput, includeSize);
    std::string_view include(reinterpret_cast<const char*>(includeData.get()), includeSize);

    if (std::filesystem::is_directory(input))
    {
        std::vector<std::unique_ptr<uint8_t[]>> files;
        std::map<XXH64_hash_t, RecompiledShader> shaders;

        for (auto& file : std::filesystem::recursive_directory_iterator(input))
        {
            if (std::filesystem::is_directory(file))
            {
                continue;
            }
            
            size_t fileSize = 0;
            auto fileData = readAllBytes(file.path().string().c_str(), fileSize);
            bool foundAny = false;
#ifdef RENUT_RECOMP
            int containerIndex = 0;
#endif

            for (size_t i = 0; fileSize > sizeof(ShaderContainer) && i < fileSize - sizeof(ShaderContainer) - 1;)
            {
                auto shaderContainer = reinterpret_cast<const ShaderContainer*>(fileData.get() + i);
                size_t dataSize = shaderContainer->virtualSize + shaderContainer->physicalSize;

                // feedingfrenzy-nx (2026-10-26; kameo-nx's form): a version 0x0E container (XDK 2135, 2571) is keyed by its own hash
                // and translated from its 0x11 form (container_0e.h).
                if (container_0e::IsContainer0E(fileData.get() + i, fileSize - i))
                {
                    const uint8_t* original = fileData.get() + i;
                    const size_t originalSize = size_t(container_0e::Rd(original, 4)) + container_0e::Rd(original, 8);
                    XXH64_hash_t hash = XXH3_64bits(original, originalSize);
                    auto shader = shaders.try_emplace(hash);
                    if (shader.second)
                    {
                        std::vector<uint8_t> converted = container_0e::Convert(original);
                        auto copy = std::make_unique<uint8_t[]>(converted.size());
                        std::memcpy(copy.get(), converted.data(), converted.size());
                        shader.first->second.data = copy.get();
                        files.emplace_back(std::move(copy));
#ifdef RENUT_RECOMP
                        std::string stem = file.path().stem().string();
                        if (containerIndex > 0)
                            stem += fmt::format(".{}", containerIndex);
                        shader.first->second.sourceName = std::move(stem);
#endif
                        foundAny = true;
                    }
#ifdef RENUT_RECOMP
                    ++containerIndex;
#endif
                    i += originalSize;
                    continue;
                }
                // culdcept-nx (2026-11-19): version 0x10 (XDK 2.0.3424's run-time compiler, Culdcept Saga): keyed by its own
                // hash and translated from its 0x11 form (container_10.h: only the definition table differs).
                if (container_10::IsContainer10(fileData.get() + i, fileSize - i))
                {
                    const uint8_t* original = fileData.get() + i;
                    const size_t originalSize = size_t(container_10::Rd(original, 4)) + container_10::Rd(original, 8);
                    XXH64_hash_t hash = XXH3_64bits(original, originalSize);
                    auto shader = shaders.try_emplace(hash);
                    if (shader.second)
                    {
                        std::vector<uint8_t> converted = container_10::Convert(original);
                        auto copy = std::make_unique<uint8_t[]>(converted.size());
                        std::memcpy(copy.get(), converted.data(), converted.size());
                        shader.first->second.data = copy.get();
                        files.emplace_back(std::move(copy));
#ifdef RENUT_RECOMP
                        std::string stem = file.path().stem().string();
                        if (containerIndex > 0)
                            stem += fmt::format(".{}", containerIndex);
                        shader.first->second.sourceName = std::move(stem);
#endif
                        foundAny = true;
                    }
#ifdef RENUT_RECOMP
                    ++containerIndex;
#endif
                    i += originalSize;
                    continue;
                }
                // renut-ultimate (port 68, 2026-11-10, blur-nx): a vertex shader with two bindings (flags bit 0x20,
                // which Renut's XGRegisterVertexShader hook reads as two slots) keeps the second binding's tables at
                // 0x1C / 0x20. It was skipped here without a word, so it stayed "not in the shader cache" every run
                // (Blur: about 1,000 run-time vertex shaders, container 0x102A1121). One microcode serves both
                // bindings and Renut takes the input layout from the declaration: the first binding's tables
                // translate it.
                if ((shaderContainer->flags & 0xFFFFFF00) == 0x102A1100 &&
                    dataSize <= (fileSize - i) &&
                    ((shaderContainer->flags & 0x20) != 0 ||
                     (shaderContainer->field1C == 0 && shaderContainer->field20 == 0) ||
                     // Port 1108 (tekken6-nx, 2026-12-26): XDK 2.0.8276 fills these two words in some containers, which
                     // were skipped without a word (missing 3D art). The zeros guard a scan through a big file against
                     // a chance match; a file that is exactly one container (a run-time capture) needs no such guard.
                     (i == 0 && dataSize == fileSize)))
                {
                    XXH64_hash_t hash = XXH3_64bits(shaderContainer, dataSize);
                    auto shader = shaders.try_emplace(hash);
                    if (shader.second)
                    {
                        shader.first->second.data = fileData.get() + i;
#ifdef RENUT_RECOMP
                        std::string stem = file.path().stem().string();
                        if (containerIndex > 0)
                            stem += fmt::format(".{}", containerIndex);
                        shader.first->second.sourceName = std::move(stem);
#endif
                        foundAny = true;
                    }

#ifdef RENUT_RECOMP
                    ++containerIndex;
#endif
                    i += dataSize;
                }
                else
                {
                    i += sizeof(uint32_t);
                }
            }

            if (foundAny)
                files.emplace_back(std::move(fileData));
        }

#ifdef RENUT_RECOMP
        if (!hlslDumpDir.empty())
            std::filesystem::create_directories(hlslDumpDir);
        // dmc_devil-nx (4858b474, Phase 3: "BANJO_DEKO3D_ONLY=1 (XenosRecomp/main.cpp)"): with BANJO_DEKO3D_SPIRV_DIR set
        // too, only the deko3d SPIR-V the Switch package is made from (tools/deko3d_shaders.py): no DXIL, no SPIR-V for
        // the PC's cache, no shader cache file (a Switch package build's run: one DXC compile a shader instead of two or
        // three). The .spv / .fail files are the same as the full run's (the same compile below). Unlike the port, every
        // shader is compiled again (it kept an existing .spv, which a changed translator would leave stale). Unset: as
        // before.
        const char* dekoOnlyDir = std::getenv("BANJO_DEKO3D_SPIRV_DIR");
        const char* dekoOnlyEnv = std::getenv("BANJO_DEKO3D_ONLY");
        const bool dekoOnly = dekoOnlyDir && *dekoOnlyDir && dekoOnlyEnv && *dekoOnlyEnv == '1';
        if (dekoOnly)
        {
            std::error_code dekoEc;
            std::filesystem::create_directories(dekoOnlyDir, dekoEc);
            fmt::println("BANJO_DEKO3D_ONLY: {} shaders, the deko3d SPIR-V alone into {}", shaders.size(), dekoOnlyDir);
        }
#endif

        std::atomic<uint32_t> progress = 0;

        const auto translateOne = [&](auto& hashShaderPair)
            {
                auto& shader = hashShaderPair.second;
                const XXH64_hash_t hash = hashShaderPair.first;

                auto recordFailure = [hash](const char* reason)
                {
                    std::lock_guard<std::mutex> lock(g_failureMutex);
                    g_failures.push_back({hash, reason});
                };

                thread_local ShaderRecompiler recompiler;
                recompiler = {};
#ifdef RENUT_RECOMP
                // renut-ultimate (from rr6-nx and vivapinata-nx, which listed the vertex shaders drawn with a plane): every vertex
                // shader writes the user clip plane's distance; the draw gives a zero plane when it has none (render/draw.cpp
                // UserClipPlane). The host geometry shaders pass it through (shaders/host/*_gs.hlsl), so every vertex shader has it.
                recompiler.userClipPlane = true;
#endif
                recompiler.recompile(shader.data, include);

                shader.specConstantsMask = recompiler.specConstantsMask;
#ifdef RENUT_RECOMP
                shader.vertexFetchMemoryMask = recompiler.vertexFetchMemoryMask;
                shader.textureFetchMask = recompiler.textureFetchMask;
                std::copy(std::begin(recompiler.memExportConstants), std::end(recompiler.memExportConstants),
                    std::begin(shader.memExportConstants));
                std::copy(std::begin(recompiler.floatConstants), std::end(recompiler.floatConstants),
                    std::begin(shader.floatConstants));
                shader.cbufLiterals = recompiler.cbufLiterals;  // banjo-nx
                if (!recompiler.indexedLiteralBases.empty())
                {
                    ++indexedLiteralShaders;
                    std::string regs;
                    for (const auto base : recompiler.indexedLiteralBases)
                        regs += fmt::format(" c{}", base);
                    fmt::print(stderr, "indexed literals {}_{:016X}: from{}\n", recompiler.isPixelShader ? "ps" : "vs", hash, regs);
                }
                shader.shaderFlags = recompiler.shaderFlags;    // banjo-nx (banjo_gpu_depth_only)
                // Ports 1201 and 1202 (fh1-nx, 2026-12-26): the shaders these two change (their text, so their variants' DKSHs).
                if (recompiler.miniFetchesLatched)
                    fmt::print(stderr, "{}\n", fmt::format("vfetch index latched {}_{:016X}: {} mini fetches read an index their full "
                        "fetch or a later write replaced", recompiler.isPixelShader ? "ps" : "vs", hash, recompiler.miniFetchesLatched));
                if (recompiler.cubeWrap)
                    fmt::print(stderr, "{}\n", fmt::format("cube directions wrapped {}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash));
                if (recompiler.hasCubeOp && !recompiler.hasCubeFetch)  // vivapinata-nx (2026-11-03)
                    fmt::print(stderr, "{}\n", fmt::format("cube values {}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash));
                if (!recompiler.fetchFilterCensus.empty())  // vivapinata-nx (2026-11-03): one line a shader, all at once
                    fmt::print(stderr, "{}\n", fmt::format("fetch filters {}_{:016X}:{}", recompiler.isPixelShader ? "ps" : "vs", hash,
                        recompiler.fetchFilterCensus));
                if (!recompiler.fetchLodCensus.empty())  // vivapinata-nx (2026-11-03)
                    fmt::print(stderr, "{}\n", fmt::format("fetch lod {}_{:016X}:{}", recompiler.isPixelShader ? "ps" : "vs", hash,
                        recompiler.fetchLodCensus));
                if (recompiler.isPixelShader)
                {
                    // banjo-nx (banjo_gpu_depth_only): the flags against the shader's own text (a kill is its only
                    // clip(); the alpha test, the blend skip and the early alpha discard in shader_common.h). A draw
                    // without its pixel shader must not lose a kill or a depth export the flags missed.
                    const bool kills = recompiler.out.find("clip(") != std::string::npos;
                    const bool depth = recompiler.out.find("SV_Depth") != std::string::npos;
                    if (kills != ((shader.shaderFlags & ShaderRecompiler::SHADER_FLAG_PIXEL_KILL) != 0))
                        recordFailure("banjo_gpu_depth_only: the kill flag does not match the shader's clip()");
                    if (depth != ((shader.shaderFlags & ShaderRecompiler::SHADER_FLAG_PIXEL_DEPTH) != 0))
                        recordFailure("banjo_gpu_depth_only: the depth flag does not match the shader's SV_Depth");
                    if (kills)
                        ++banjoKillShaders;
                    if (depth)
                        ++banjoDepthShaders;
                }
                shader.vertexInputs = recompiler.vertexInputs;

                // banjo-nx (package 27): the first of the two runs around tools/renut_early_alpha.py only dumps the
                // pixel shaders (BANJO_HLSL_DUMP_ONLY): no compile, and its cache file is thrown away.
                const bool dumpOnly = std::getenv("BANJO_HLSL_DUMP_ONLY") != nullptr;
                if (!hlslDumpDir.empty() && (recompiler.isPixelShader || !dumpOnly))
                {
                    auto path = std::filesystem::path(hlslDumpDir) /
                        (shader.sourceName.empty()
                            ? fmt::format("{}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash)
                            : shader.sourceName);
                    path += ".hlsl";

                    std::string contents = fmt::format(
                        "// {} shader  hash=0x{:016X}  specConstants=0x{:X}\n",
                        recompiler.isPixelShader ? "pixel" : "vertex",
                        hash, recompiler.specConstantsMask);
                    contents.append(recompiler.out);
                    writeAllBytes(path.string().c_str(), contents.data(), contents.size());
                }
                if (dumpOnly)
                    return;

                // banjo-nx (package 27): a pass over the HLSL between two runs of this tool (tools/renut_early_alpha.py,
                // banjo_gpu_early_alpha): the first run dumps (XENOS_RECOMP_HLSL_DUMP), the pass rewrites the dumps,
                // and the second run compiles the file of BANJO_HLSL_OVERRIDE with this shader's dump name instead of
                // its own text where there is one. If the rewritten text does not compile, the shader's own text is
                // compiled instead (a shader is never lost to the pass).
                std::string originalHlsl;
                if (const char* overrideDir = std::getenv("BANJO_HLSL_OVERRIDE"); overrideDir && *overrideDir)
                {
                    auto path = std::filesystem::path(overrideDir) /
                        (shader.sourceName.empty()
                            ? fmt::format("{}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash)
                            : shader.sourceName);
                    path += ".hlsl";
                    std::error_code ec;
                    if (std::filesystem::is_regular_file(path, ec))
                    {
                        size_t size = 0;
                        auto bytes = readAllBytes(path.string().c_str(), size);
                        if (bytes && size)
                        {
                            originalHlsl = std::move(recompiler.out);
                            recompiler.out.assign(reinterpret_cast<const char*>(bytes.get()), size);
                        }
                    }
                }
#endif

                thread_local DxcCompiler dxcCompiler;

#ifdef RENUT_RECOMP
                if (dekoOnly)  // dmc_devil-nx: the deko3d SPIR-V alone, as the BANJO_DEKO3D_SPIRV_DIR block below makes it
                {
                    const std::string stem = fmt::format("{}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash);
                    IDxcBlob* deko = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, false, true, true);
                    if (deko == nullptr && !originalHlsl.empty())
                    {
                        // banjo-nx: the override did not compile; the shader's own text (as the full run's fallback).
                        recompiler.out = std::move(originalHlsl);
                        originalHlsl.clear();
                        banjoOverrideFallbacks.fetch_add(1, std::memory_order_relaxed);
                        deko = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, false, true, true);
                    }
                    if (deko != nullptr)
                    {
                        const std::string path = (std::filesystem::path(dekoOnlyDir) / (stem + ".spv")).string();
                        writeAllBytes(path.c_str(), deko->GetBufferPointer(), deko->GetBufferSize());
                        deko->Release();
                    }
                    else
                    {
                        const std::string path = (std::filesystem::path(dekoOnlyDir) / (stem + ".fail")).string();
                        writeAllBytes(path.c_str(), "dxc", 3);
                    }
                    size_t dekoProgress = ++progress;
                    if ((dekoProgress % 500) == 0 || dekoProgress == shaders.size())
                        fmt::println("deko3d SPIR-V... {}/{}", dekoProgress, shaders.size());
                    return;
                }
#endif

#ifdef XENOS_RECOMP_DXIL
                shader.dxil = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, recompiler.specConstantsMask != 0, false);
#ifdef RENUT_RECOMP
                if (shader.dxil == nullptr && !originalHlsl.empty())
                {
                    // banjo-nx: the override did not compile; the shader's own text (above).
                    recompiler.out = std::move(originalHlsl);
                    originalHlsl.clear();
                    banjoOverrideFallbacks.fetch_add(1, std::memory_order_relaxed);
                    shader.dxil = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, recompiler.specConstantsMask != 0, false);
                }
#endif
                if (shader.dxil == nullptr)
                {
                    recordFailure("dxc-dxil-compile-failed");
                    return;
                }
                if (*(reinterpret_cast<uint32_t*>(shader.dxil->GetBufferPointer()) + 1) == 0)
                {
                    recordFailure("dxil-not-signed");
                    return;
                }
#endif

                IDxcBlob* spirv = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, false, true);
#ifdef RENUT_RECOMP
                if (spirv == nullptr && !originalHlsl.empty())
                {
                    // banjo-nx: as above, for SPIR-V (and the DXIL is the override's: compile both from the original).
                    recompiler.out = std::move(originalHlsl);
                    originalHlsl.clear();
                    banjoOverrideFallbacks.fetch_add(1, std::memory_order_relaxed);
#ifdef XENOS_RECOMP_DXIL
                    shader.dxil = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, recompiler.specConstantsMask != 0, false);
#endif
                    spirv = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, false, true);
                }
#endif
                if (spirv == nullptr)
                {
                    recordFailure("dxc-spirv-compile-failed");
                    return;
                }

                if (!smolv::Encode(spirv->GetBufferPointer(), spirv->GetBufferSize(), shader.spirv, smolv::kEncodeFlagStripDebugInfo))
                {
                    spirv->Release();
                    recordFailure("smolv-encode-failed");
                    return;
                }

                spirv->Release();

#ifdef RENUT_RECOMP
                // banjo-nx (deko3d renderer, docs/deko3d-renderer.md): with BANJO_DEKO3D_SPIRV_DIR, also the SPIR-V the
                // deko3d build converts (tools/deko3d_shaders.py): -DBANJO_DEKO3D, D3D clip space. <dir>/<vs|ps>_<hash>.spv,
                // and <hash>.fail with DXC's reason when it does not compile. Game data: the build tree only.
                if (const char* dekoDir = std::getenv("BANJO_DEKO3D_SPIRV_DIR"); dekoDir && *dekoDir)
                {
                    const std::string stem = fmt::format("{}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash);
                    std::error_code ec;
                    std::filesystem::create_directories(dekoDir, ec);
                    IDxcBlob* deko = dxcCompiler.compile(recompiler.out, recompiler.isPixelShader, false, true, true);
                    if (deko != nullptr)
                    {
                        const std::string path = (std::filesystem::path(dekoDir) / (stem + ".spv")).string();
                        writeAllBytes(path.c_str(), deko->GetBufferPointer(), deko->GetBufferSize());
                        deko->Release();
                    }
                    else
                    {
                        const std::string path = (std::filesystem::path(dekoDir) / (stem + ".fail")).string();
                        writeAllBytes(path.c_str(), "dxc", 3);
                    }
                }
#endif

                size_t currentProgress = ++progress;
                if ((currentProgress % 10) == 0 || (currentProgress == shaders.size() - 1))
                    fmt::println("Recompiling shaders... {}%", currentProgress / float(shaders.size()) * 100.0f);
            };
#ifdef __linux__  // port 1768 (svr2007-nx, 2026-12-27): libstdc++'s parallel for_each needs TBB: plain threads there
        {
            std::vector<decltype(&*shaders.begin())> all;
            for (auto& pair : shaders) all.push_back(&pair);
            std::atomic<size_t> next{0};
            std::vector<std::thread> workers;
            for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t)
                workers.emplace_back([&] { for (size_t k; (k = next++) < all.size();) translateOne(*all[k]); });
            for (auto& worker : workers) worker.join();
        }
#else
        std::for_each(std::execution::par_unseq, shaders.begin(), shaders.end(), translateOne);
#endif

        if (!g_failures.empty())
        {
            fmt::println(stderr, "Recompile failures ({}):", g_failures.size());
            for (const auto& failure : g_failures)
                fmt::println(stderr, "  hash=0x{:016X} reason={}", failure.hash, failure.reason);
            // renut-ultimate (2026-11-20, port 194; TFU-nx's of 2026-11-11, via S4ep1-nx): left out of the cache instead
            // of failing the build (a game's packs give thousands of shaders, captured or dumped; one the translator
            // cannot take stays out, and the renderer captures it again and logs it). BANJO_RECOMP_FAILURES_FATAL=1: the
            // old behaviour, the build stops.
            if (const char* fatal = std::getenv("BANJO_RECOMP_FAILURES_FATAL"); fatal && *fatal == '1')
                return 2;
            for (const auto& failure : g_failures)
                shaders.erase(failure.hash);
            fmt::println(stderr, "Those {} shaders are left out of the cache.", g_failures.size());
        }

#ifdef RENUT_RECOMP
        if (dekoOnly)  // dmc_devil-nx: no shader cache file in this mode
        {
            fmt::println("BANJO_DEKO3D_ONLY done: {} shaders, {} rewritten shaders kept their own text",
                         shaders.size(), banjoOverrideFallbacks.load());
            return 0;
        }
        fmt::println("banjo-nx: {} predicated blocks without a branch, {} memory fetches in them, {} with a known predicate "
                     "(banjo_pred_select.h)",
                     banjo_pred_select::g_blocks.load(), banjo_pred_select::g_fetches.load(), banjo_pred_select::g_known.load());
        if (renut_quad_gradients::Mode())  // port 1149
            fmt::println("renut: {} fetches in branches take the whole quad's differences (RENUT_RECOMP_QUAD_GRADIENTS={})",
                         renut_quad_gradients::g_fetches.load(), renut_quad_gradients::Mode());
        fmt::println("banjo-nx: {} bool specialization constants in {} shaders (banjo_bool_spec.h)",
                     banjo_bool_spec::g_constants.load(), banjo_bool_spec::g_shaders.load());
        fmt::println("banjo-nx: {} rewritten shaders (BANJO_HLSL_OVERRIDE) did not compile and kept their own text",
                     banjoOverrideFallbacks.load());
        fmt::println("banjo-nx: {} pixel shaders kill pixels, {} write depth (banjo_gpu_depth_only keeps them)",
                     banjoKillShaders.load(), banjoDepthShaders.load());
        fmt::println("vivapinata-nx: {} shaders read a literal array through a0 or aL: those literals go to the constant buffer",
                     indexedLiteralShaders.load());
#endif
        fmt::println("Creating shader cache...");

        StringBuffer f;
#ifdef REBLUE_RECOMP
        f.println("#include \"gpu/shaders/shader_cache.h\"");
#else
        f.println("#include \"shader_cache.h\"");
#endif
        f.println("ShaderCacheEntry g_shaderCacheEntries[] = {{");

        std::vector<uint8_t> dxil;
        std::vector<uint8_t> spirv;
#ifdef RENUT_RECOMP
        StringBuffer vertexInputs;
        size_t vertexInputCount = 0;
        StringBuffer literals;     // banjo-nx (banjo_gpu_literals_cbuf): g_shaderLiterals
        size_t literalCount = 0;
#endif

        for (auto& [hash, shader] : shaders)
        {
#ifdef RENUT_RECOMP
            const uint32_t* me = shader.memExportConstants;
            const uint32_t* fc = shader.floatConstants;
            f.println("\t{{ 0x{:X}, {}, {}, {}, {}, {}, 0x{:X}, 0x{:X}, {{ 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X} }}, "
                "{{ 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X} }}, {}, {}, {}, {}, 0x{:X} }},",
                hash, dxil.size(), (shader.dxil != nullptr) ? shader.dxil->GetBufferSize() : 0, spirv.size(), shader.spirv.size(), shader.specConstantsMask,
                shader.vertexFetchMemoryMask, shader.textureFetchMask,
                me[0], me[1], me[2], me[3], me[4], me[5], me[6], me[7],
                fc[0], fc[1], fc[2], fc[3], fc[4], fc[5], fc[6], fc[7],
                vertexInputCount, shader.vertexInputs.size(), literalCount, shader.cbufLiterals.size(),
                shader.shaderFlags);
            for (const auto& l : shader.cbufLiterals)
                literals.println("\t{{ {}, {{ 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X} }} }},", l[0], l[1], l[2], l[3], l[4]);
            literalCount += shader.cbufLiterals.size();
            for (const auto& input : shader.vertexInputs)
            {
                vertexInputs.println("\t{{ {}, {}, {}, {}, {}, {}, {} }},", input.usage, input.usageIndex, input.fetchIndex,
                    input.format, input.flags, input.strideDwords, input.offsetDwords);
            }
            vertexInputCount += shader.vertexInputs.size();
#else
            f.println("\t{{ 0x{:X}, {}, {}, {}, {}, {} }},",
                hash, dxil.size(), (shader.dxil != nullptr) ? shader.dxil->GetBufferSize() : 0, spirv.size(), shader.spirv.size(), shader.specConstantsMask);
#endif

            if (shader.dxil != nullptr)
            {
                dxil.insert(dxil.end(), reinterpret_cast<uint8_t *>(shader.dxil->GetBufferPointer()),
                    reinterpret_cast<uint8_t *>(shader.dxil->GetBufferPointer()) + shader.dxil->GetBufferSize());
            }
            
            spirv.insert(spirv.end(), shader.spirv.begin(), shader.spirv.end());
        }

        f.println("}};");

#ifdef RENUT_RECOMP
        // An empty array is not valid C++; the extra entry is never indexed.
        f.println("ShaderVertexInput g_shaderVertexInputs[] = {{");
        f.out += vertexInputs.out;
        f.println("\t{{ 0, 0, 0, 0, 0, 0, 0 }},");
        f.println("}};");
        // banjo-nx (banjo_gpu_literals_cbuf): the literal registers the shaders read from their constant buffers.
        f.println("ShaderLiteral g_shaderLiterals[] = {{");
        f.out += literals.out;
        f.println("\t{{ 0, {{ 0, 0, 0, 0 }} }},");
        f.println("}};");
#endif

        fmt::println("Compressing DXIL cache...");

        int level = ZSTD_maxCLevel();
        // Port 194 (TFU-nx's of 2026-11-11): TFU's level packs gave about 13,000 shaders, and written as number lists the
        // cache was a 400 MB source file. The compressed blobs go to files next to it and the source takes them with
        // #embed (clang 19+, GCC 15+; the PC's clang 22 and devkitA64's GCC 16 here), unless BANJO_SHADER_CACHE_LIST=1.
        // Level 19 for big caches (22 took minutes).
        const bool listBlobs = [] {
            const char* v = std::getenv("BANJO_SHADER_CACHE_LIST");
            return v && *v == '1';
        }();
        if (shaders.size() > 4000)
            level = 19;
        auto embedBlob = [&](const std::vector<uint8_t>& blob, const char* suffix)
        {
            if (listBlobs)
            {
                for (auto data : blob)
                    f.print("{},", data);
                return;
            }
            std::string path = std::filesystem::absolute(std::string(output) + suffix).string();
            for (auto& c : path)
                if (c == '\\')
                    c = '/';
            writeAllBytes(path.c_str(), blob.data(), blob.size());
            // clang takes #embed in C++ as an extension and says so (-Wc23-extensions): quiet there only.
            f.print("\n#if defined(__clang__)\n#pragma clang diagnostic push\n"
                    "#pragma clang diagnostic ignored \"-Wc23-extensions\"\n#endif\n");
            f.print("#embed \"{}\"\n", path);
            f.print("#if defined(__clang__)\n#pragma clang diagnostic pop\n#endif\n");
        };

#ifdef XENOS_RECOMP_DXIL
        std::vector<uint8_t> dxilCompressed(ZSTD_compressBound(dxil.size()));
        dxilCompressed.resize(ZSTD_compress(dxilCompressed.data(), dxilCompressed.size(), dxil.data(), dxil.size(), level));

        f.print("const uint8_t g_compressedDxilCache[] = {{");

        embedBlob(dxilCompressed, ".dxil.zst");

        f.println("}};");
        f.println("const size_t g_dxilCacheCompressedSize = {};", dxilCompressed.size());
        f.println("const size_t g_dxilCacheDecompressedSize = {};", dxil.size());
#endif

        fmt::println("Compressing SPIRV cache...");

        std::vector<uint8_t> spirvCompressed(ZSTD_compressBound(spirv.size()));
        spirvCompressed.resize(ZSTD_compress(spirvCompressed.data(), spirvCompressed.size(), spirv.data(), spirv.size(), level));

        f.print("const uint8_t g_compressedSpirvCache[] = {{");

        embedBlob(spirvCompressed, ".spirv.zst");

        f.println("}};");

        f.println("const size_t g_spirvCacheCompressedSize = {};", spirvCompressed.size());
        f.println("const size_t g_spirvCacheDecompressedSize = {};", spirv.size());
        f.println("const size_t g_shaderCacheEntryCount = {};", shaders.size());
#ifdef RENUT_RECOMP
        // Entries carry vertexFetchMemoryMask, textureFetchMask, memExportConstants,
        // floatConstants and their range of g_shaderVertexInputs; 6: shaders with the
        // screen-space viewport epilogue and the rewritten memExport; 7 (banjo-nx, package 28):
        // shaderFlags.
        f.println("extern const uint32_t g_shaderCacheLayout = 7;");
#endif

        writeAllBytes(output, f.out.data(), f.out.size());
    }
    else
    {
        ShaderRecompiler recompiler;
        size_t fileSize;
        recompiler.recompile(readAllBytes(input, fileSize).get(), include);
        writeAllBytes(output, recompiler.out.data(), recompiler.out.size());
    }

    return 0;
}
