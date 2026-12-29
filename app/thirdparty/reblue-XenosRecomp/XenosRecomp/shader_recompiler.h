#pragma once

#if defined(RENUT_RECOMP) && (defined(REBLUE_RECOMP) || defined(UNLEASHED_RECOMP))
#error RENUT_RECOMP cannot be combined with another game's recompiler define.
#endif

#include "shader.h"
#include "shader_code.h"
#ifdef RENUT_XENOS_XMUL
#include "xenos_product.h"
#endif

#include <set>

struct StringBuffer
{
    std::string out;

    template<class... Args>
    void print(fmt::format_string<Args...> fmt, Args&&... args)
    {
        fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
    }

    template<class... Args>
    void println(fmt::format_string<Args...> fmt, Args&&... args)
    {
        fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
        out += '\n';
    }
};

struct ShaderRecompiler : StringBuffer
{
    uint32_t indentation = 0;
    bool isPixelShader = false;
    const uint8_t* constantTableData = nullptr;
    std::unordered_map<uint32_t, VertexElement> vertexElements;
    std::unordered_map<uint32_t, std::string> interpolators;
    std::unordered_map<uint32_t, const ConstantInfo*> float4Constants;
    std::unordered_map<uint32_t, const char*> boolConstants;
    std::unordered_map<uint32_t, const char*> samplers;
    std::unordered_map<uint32_t, uint32_t> ifEndLabels;
#ifdef RENUT_RECOMP
    // Structured if/else emission: instruction indices where a "} else {" is
    // emitted (then-branch close is part of the event, not ifEndLabels).
    std::unordered_set<uint32_t> elseLabels;
    // ssasr-nx (2026-11-25): do-while loops closed by a backward conditional jump: the instruction indices where a
    // "do {" opens (the jump's target) and the jumps that close one with "} while (condition);".
    std::unordered_set<uint32_t> doLabels;
    std::unordered_set<uint32_t> doWhileEnds;
#endif
    uint32_t specConstantsMask = 0;

#ifdef UNLEASHED_RECOMP
    bool hasMtxProjection = false;
    bool hasMtxPrevInvViewProjection = false;
#endif

#ifdef RENUT_RECOMP
    // Registers defined by the definition table; they are locals, not constant buffer reads.
    std::unordered_set<uint32_t> literalConstants;
#ifdef RENUT_XENOS_XMUL
    // nfsmw-nx (the 285's xmul, xenos_product.h): the definition table's literal components ("c12.x" -> bits), and the
    // products written with and without their guard.
    xenos_product::Literals productLiterals;
    xenos_product::Emitter products;
#endif
    // banjo-nx (banjo_gpu_literals_cbuf, package 27): the literal registers some component of which the shader reads
    // from its constant buffer (register, then its four words), for the renderer to write there (main.cpp's
    // g_shaderLiterals).
    std::vector<std::array<uint32_t, 5>> cbufLiterals;
    // vivapinata-nx (2026-11-03, the title's tall grass): every literal register, and the literal registers an indexed read starts
    // from. Such an array and the literals running on from it go in cbufLiterals, not only the ones NAK cannot encode: VS
    // D6F1A0B2's c[240+a0] blade heights have clean values, were inlined, and read as zero. Not every literal of a shader that
    // indexes: the skinning shaders' c[0+a0] bones run over their c248-c251 on big skeletons, the game writes those after binding
    // the shader, and overlaying the literals there broke the skinning (the tower's smoke went).
    std::vector<std::array<uint32_t, 5>> allLiterals;
    std::set<uint32_t> indexedLiteralBases;
    uint32_t loopDepth = 0;
    // Mini vertex fetches reuse the fetch constant, stride and index of the last full fetch.
    VertexFetchInstruction lastFullVertexFetch{};
    // Set once an ALU or texture instruction has written r0.x, which holds the vertex index when
    // the shader starts. A vertex element fetched by any other index (instanced meshes compute it
    // from the vertex index) reads memory rather than the per-vertex input layout. Vertex fetch
    // results do not count: the fetches of a clause all index by the value they start with.
    bool vertexIndexOverwritten = false;
    // Port 1140 (RENUT_RECOMP_DOT_ORDER=1): which lane of a vertex fetch each register lane still holds (1 to 4; 0: anything
    // else). It only picks an order of additions, so a wrong guess behind a jump cannot change what is summed.
    std::array<std::array<uint8_t, 4>, 128> fetchedLanes{};
    // Whether the last full vertex fetch (whose index mini fetches reuse) indexed by the vertex index.
    bool lastFullFetchByVertexIndex = true;
    // Whether the last full vertex fetch has its constant, stride and format in the microcode
    // (bundle meshes, drawn with no declaration) rather than patched in by D3DVertexShader_Bind.
    bool lastFullFetchBaked = false;
    // Whether the last full vertex fetch reads an element of the bound declaration (format and
    // stride patched in by D3DVertexShader_Bind, zeros in the microcode) by an index other than
    // the vertex index: N&B's leaf cards read their per-card data at the vertex index / 4. The
    // host describes the declaration's element for it (vfetchBound in shader_common.h).
    bool lastFullFetchBoundByOtherIndex = false;
    // Inputs vfetchBound can describe: SharedConstants holds one descriptor per vertexInputs slot.
    static constexpr size_t MAX_BOUND_FETCHES = 16;
    // Vertex fetch constants read through vfetchMemory, bit i = fetch index 64 + i. The host
    // copies these buffers for each draw.
    uint32_t vertexFetchMemoryMask = 0;
    // Port 1201 (fh1-nx, KazekiKitten, 2026-12-26): a mini vertex fetch goes on from the address its last full fetch
    // latched, whatever became of the index register since. Where that register was written between the two (often by the
    // full fetch itself: vfetch_full r0.xyz_, r0.x / vfetch_mini r1), the index is kept in renutFetchIndex by the full
    // fetch (the text FETCH_INDEX_PLACEHOLDER keeps a place for) and the minis read it; else they read the register, as
    // before, so the other shaders' text stays as it was.
    bool fullIndexOverwritten = false;   // the last full fetch's index register was written since
    bool forwardOnly = true;             // the text's order is the order of execution (no loop, no state machine)
    uint32_t currentCf = 0;              // the control flow instruction being written out
    uint32_t fullFetchCf = 0;            // ... of the last full fetch
    uint32_t fullFetchCount = 0;         // the last full fetch's number, from 1
    std::set<uint32_t> latchedFetches;   // the full fetches whose index is kept
    uint32_t miniFetchesLatched = 0;     // the mini fetches that read the kept index (main.cpp's census line)
    std::vector<std::string> fetchLatches;  // each full fetch's own line, put in where it is in latchedFetches
    std::string fetchIndexText(const VertexFetchInstruction& instr);
    void noteIndexWrites(uint32_t reg, bool relative, bool writes);
    // Texture fetch constants the shader samples, bit i = fetch constant i.
    uint32_t textureFetchMask = 0;
    // Float constant registers the shader uses as memexport stream constants, bit i = register i:
    // the XDK compiler gives each export stream a constant (XGRAPHICS::DoMemExport, 0x828E0D80,
    // through CP_AllocExportConst) and adds it to the scaled element index as it writes eA, so it
    // is the last operand of that instruction. The host reads them to find the memory each draw
    // exports to.
    uint32_t memExportConstants[8] = {};
    // Float constant registers the shader reads, bit i = register i; all of them when it indexes
    // the register file (a0 / aL). The host uploads and compares only these for each draw.
    uint32_t floatConstants[8] = {};
    // The vertex shader writes the kill flag (oPts.z): the XDK compiler then gives it a kill export
    // mode, and the GPU drops a primitive whose vertices all have a non-zero flag (N&B's D3D never
    // sets PA_CL_CLIP_CNTL.vtx_kill_or). The grass kills its blades where the density map is
    // below their threshold.
    bool hasVertexKill = false;
    bool userClipPlane = false;  // vivapinata-nx (from rr6-nx): set by the caller, this vertex shader writes SV_ClipDistance0 (renut-ultimate: every vertex shader, main.cpp)
    // vivapinata-nx (2026-11-03): the vertex shader fetches by r1.y or r1.z: a tessellated list's control points, which the
    // host gives it through renutControlPoints (shader_common.h).
    bool fetchesControlPoints = false;
    // Port 916 (hardened at the merge): a setGradientsH / setGradientsV or a fetch with register gradients; only such a shader
    // declares gradH and gradV (REG_GRADIENTS_PLACEHOLDER), so the other shaders' text stays as it was.
    bool usesRegGradients = false;
    // vivapinata-nx (2026-11-03): a cube instruction, and a cube fetch: without a fetch the shader reads the cube's numbers itself.
    bool hasCubeOp = false;
    bool hasCubeFetch = false;
    bool cubeWrap = false;  // port 1202: more cube ops can run than the array has places (RENUT_CUBE_WRAP; main.cpp's census)
    // vivapinata-nx (2026-11-03, census): the texture fetches that name their own filters (slot: mag, min, mip).
    std::string fetchFilterCensus;
    std::string fetchLodCensus;
    // banjo-nx (banjo_gpu_depth_only, package 28): what a pixel shader does besides its colours, which a draw without
    // it would lose: SHADER_FLAG_PIXEL_KILL a kill instruction (clip), SHADER_FLAG_PIXEL_DEPTH a depth export (SV_Depth).
    // The alpha test and banjoBlendSkip are the draw's (the renderer knows them); memexport is memExportConstants.
    static constexpr uint32_t SHADER_FLAG_PIXEL_KILL = 1;
    static constexpr uint32_t SHADER_FLAG_PIXEL_DEPTH = 2;
    // tekken6-nx (2026-11-25): bit SHADER_FLAG_CUBE_SHIFT + i: fetch constant i is sampled as a cube.
    static constexpr uint32_t SHADER_FLAG_CUBE_SHIFT = 4;
    uint32_t shaderFlags = 0;
    // banjo-nx (banjo_gpu_output_trim, package 28): the pixel shader's PIXEL_SHADER_OUTPUT_* (its declared outputs).
    uint32_t pixelOutputs = 0;
    // Each vertex element the shader fetches, as its vfetch describes it: what a vertex
    // declaration would say. N&B draws bundle meshes with no declaration set; the host builds
    // their input layout from this.
    struct VertexInput
    {
        uint8_t usage;
        uint8_t usageIndex;
        uint8_t fetchIndex;    // Xenos vertex fetch constant 0..95
        uint8_t format;        // GPUVERTEXFORMAT
        uint8_t flags;         // 1 signed, 2 integer, 4 fetched by vfetchBound (see above)
        uint8_t strideDwords;
        uint16_t offsetDwords;
    };
    std::vector<VertexInput> vertexInputs;
#endif

#ifdef REBLUE_RECOMP
    bool hasShadowTexture = false;
    uint32_t shadowTapUVCount = 0;
    std::unordered_map<uint32_t, uint32_t> shadowTapSlots;
#endif

    void indent()
    {
        for (uint32_t i = 0; i < indentation; i++)
            out += '\t';
    }

    void printDstSwizzle(uint32_t dstSwizzle, bool operand);
    void printDstSwizzle01(uint32_t dstRegister, uint32_t dstSwizzle);

    void recompile(const VertexFetchInstruction& instr, uint32_t address);
    void recompile(const TextureFetchInstruction& instr, bool bicubic);
    void recompile(const AluInstruction& instr);

#ifdef RENUT_RECOMP
    void recompileConstants(const uint8_t* shaderData);
#endif

    void recompile(const uint8_t* shaderData, const std::string_view& include);
};
