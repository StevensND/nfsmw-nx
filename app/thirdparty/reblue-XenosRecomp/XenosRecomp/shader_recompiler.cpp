#include "shader_recompiler.h"
#include "shader_common.h"
#include "renut_interpolators.h"  // port 576: RENUT_INTERPOLATOR_TANGENT1 (the host geometry shaders read it too)
#ifdef RENUT_RECOMP
#include "banjo_pred_select.h"  // banjo-nx: predicated blocks without a branch
#ifdef NFSMW_QUAD_LOD
#include "nfsmw_quad_lod.h"  // nfsmw-nx (Deko3D-NFSMW's build 282)
#include <unordered_set>
#endif
#include "renut_quad_gradients.h"  // port 1149
#include "banjo_bool_spec.h"    // banjo-nx: bool constants as specialization constants
#include <cstdlib>  // asura-nx: std::getenv (ASURA_LOG_RSQ_ABS)
#include <set>
#endif

#ifdef RENUT_RECOMP
// Stands in the vertex shader's parameter list for the kill output (hasVertexKill).
static constexpr std::string_view KILL_OUTPUT_PLACEHOLDER = "/*renut kill output*/";
static constexpr std::string_view LOOP_CONSTANTS_PLACEHOLDER = "/*renut loop constants*/";  // halo3-nx
// vivapinata-nx (2026-11-03): stands for the cube instruction's helper: cube, or cubeValues in a shader with no cube fetch.
static constexpr std::string_view CUBE_OP_PLACEHOLDER = "renutCubeOp";
// pgr3-nx (2026-12-02): where RENUT_CUBE_SLOTS goes, ahead of shader_common.h (see the end of recompile).
static constexpr std::string_view CUBE_SLOTS_PLACEHOLDER = "//@renut_cube_slots@\n";
// vivapinata-nx (2026-11-03): stands after renutVertexRegisters for the control points' read (fetchesControlPoints).
static constexpr std::string_view CONTROL_POINTS_PLACEHOLDER = "/*renut control points*/";
// Port 1201: where renutFetchIndex is declared, when the shader keeps an index (shader_recompiler.h, fullIndexOverwritten).
// Ahead of full fetch N stands "/*renut fetch index N*/", for the line that keeps its index.
static constexpr std::string_view FETCH_INDEX_PLACEHOLDER = "/*renut fetch index*/";
// Port 916: stands where gradH and gradV are declared, filled only for a shader that uses them (usesRegGradients).
static constexpr std::string_view REG_GRADIENTS_PLACEHOLDER = "/*renut gradients*/";
#endif

static constexpr char SWIZZLES[] = 
{ 
    'x',
    'y', 
    'z', 
    'w', 
    '0', 
    '1',
    '_',
    '_'
};

static constexpr const char* USAGE_TYPES[] =
{
#ifdef RENUT_RECOMP
    // N&B vertex formats are patched in at runtime from the vertex declaration, so the
    // host input layout decodes every element to float4 (normalized/DEC3N/half included).
    "float4", // POSITION
    "float4", // BLENDWEIGHT
    "float4", // BLENDINDICES
    "float4", // NORMAL
    "float4", // PSIZE
    "float4", // TEXCOORD
    "float4", // TANGENT
    "float4", // BINORMAL
#else
    "float4", // POSITION
    "float4", // BLENDWEIGHT
    "uint4", // BLENDINDICES
#ifdef REBLUE_RECOMP
    // BD IA-decodes SNORM normals to float; swapFloats undoes the engine int16-pair swap, DEC3N goes through tfetchR11G11B10.
    "float4", // NORMAL
#else
    "uint4", // NORMAL
#endif
    "float4", // PSIZE
    "float4", // TEXCOORD
#ifdef REBLUE_RECOMP
    "float4", // TANGENT
    "float4", // BINORMAL
#else
    "uint4", // TANGENT
    "uint4", // BINORMAL
#endif
#endif
    "float4", // TESSFACTOR
    "float4", // POSITIONT
    "float4", // COLOR
    "float4", // FOG
    "float4", // DEPTH
    "float4", // SAMPLE
};

static constexpr const char* USAGE_VARIABLES[] =
{
    "Position",
    "BlendWeight",
    "BlendIndices",
    "Normal",
    "PointSize",
    "TexCoord",
    "Tangent",
    "Binormal",
    "TessFactor",
    "PositionT",
    "Color",
    "Fog",
    "Depth",
    "Sample"
};

static constexpr const char* USAGE_SEMANTICS[] =
{
    "POSITION",
    "BLENDWEIGHT",
    "BLENDINDICES",
    "NORMAL",
    "PSIZE",
    "TEXCOORD",
    "TANGENT",
    "BINORMAL",
    "TESSFACTOR",
    "POSITIONT",
    "COLOR",
    "FOG",
    "DEPTH",
    "SAMPLE"
};

struct DeclUsageLocation
{
    DeclUsage usage;
    uint32_t usageIndex;
    uint32_t location;
};

static constexpr DeclUsageLocation USAGE_LOCATIONS[] =
{
#if defined(RENUT_RECOMP)
    #define RENUT_VERTEX_LOCATION_ROW(usage, index, location) { DeclUsage::usage, index, location },
    RENUT_VERTEX_INPUT_LOCATIONS(RENUT_VERTEX_LOCATION_ROW)
    #undef RENUT_VERTEX_LOCATION_ROW
#elif defined(REBLUE_RECOMP)
    #define REBLUE_VERTEX_LOCATION_ROW(usage, index, location) { DeclUsage::usage, index, location },
    REBLUE_VERTEX_INPUT_LOCATIONS(REBLUE_VERTEX_LOCATION_ROW)
    #undef REBLUE_VERTEX_LOCATION_ROW
#else
    { DeclUsage::Position, 0, 0 },
    { DeclUsage::Normal, 0, 1 },
    { DeclUsage::Tangent, 0, 2 },
    { DeclUsage::Binormal, 0, 3 },
    { DeclUsage::TexCoord, 0, 4 },
    { DeclUsage::TexCoord, 1, 5 },
    { DeclUsage::TexCoord, 2, 6 },
    { DeclUsage::TexCoord, 3, 7 },
    { DeclUsage::Color, 0, 8 },
    { DeclUsage::BlendIndices, 0, 9 },
    { DeclUsage::BlendWeight, 0, 10 },
    { DeclUsage::Color, 1, 11 },
    { DeclUsage::TexCoord, 4, 12 },
    { DeclUsage::TexCoord, 5, 13 },
    { DeclUsage::TexCoord, 6, 14 },
    { DeclUsage::TexCoord, 7, 15 },
    { DeclUsage::Position, 1, 15 },
#endif
};

// renut-ultimate (ssasr-nx's do-while structuring): RENUT_RECOMP_DO_WHILE=0 in the environment, every backward
// conditional jump a switch(pc) state machine, as before.
static bool DoWhileOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_RECOMP_DO_WHILE"); return !(v && v[0] == '0'); }();
    return on;
}

// Port 915 (evil_within-nx dbd9f88a): a loop constant's count and start are unsigned bytes (see shader_common.h's
// g_LoopConstant). RENUT_RECOMP_LOOP_UNSIGNED=0 in the translator's environment: signed bytes, as before.
// Port 916 (evil_within-nx dbd9f88a): setGradientsH / setGradientsV and the fetches that use their gradients (useRegGradients).
// RENUT_RECOMP_REG_GRADIENTS=0 in the translator's environment: the gradients are left out and such a fetch samples as a
// plain one, as before.
static bool RegGradientsOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_RECOMP_REG_GRADIENTS"); return !(v && v[0] == '0'); }();
    return on;
}

static bool LoopCountUnsigned()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_RECOMP_LOOP_UNSIGNED"); return !(v && v[0] == '0'); }();
    return on;
}

#ifdef RENUT_RECOMP
// renut-ultimate (itc-nx): Xbox 360 shader compiler outlines cold branches inside a LoopStart..LoopEnd past
// ExecEnd and jumps unconditionally back to the merge point inside the loop. Without splicing them back in,
// the backward jump defeats structure and forces a switch(pc) state machine (255 GPRs / 34 KB scratch in uam).
static bool SpliceOutlinedOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_RECOMP_SPLICE_OUTLINED"); return !(v && v[0] == '0'); }();
    return on;
}

// pgr3-nx (2026-12-02): RENUT_CUBE_REGISTERS=0 in the environment, every shader keeps the cube ops' directions in the
// array (CubeMapData, shader_common.h) as before.
static bool CubeRegistersOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_CUBE_REGISTERS"); return !(v && v[0] == '0'); }();
    return on;
}

// Port 1201 (fh1-nx, 2026-12-26): RENUT_RECOMP_MINI_LATCH=0 in the environment, a mini vertex fetch reads the full fetch's
// index register again, whatever wrote it since, as before.
static bool MiniLatchOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_RECOMP_MINI_LATCH"); return !(v && v[0] == '0'); }();
    return on;
}

// Port 1202 (fh1-nx, 2026-12-26): RENUT_CUBE_WRAP=0 in the environment, a cube op past the array's 16 directions writes
// nothing and its fetch reads past the array, as before.
static bool CubeWrapOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_CUBE_WRAP"); return !(v && v[0] == '0'); }();
    return on;
}

// pgr3-nx (2026-12-02): every CF instruction runs at most once in a pass of the shader (no loop, call or return
// instruction, and the jumps and fall-throughs make an acyclic graph: Kahn's algorithm places them all, as port 475's
// census), so each cube op in the shader's text runs at most once.
static bool EachCfRunsOnce(const std::vector<ControlFlowInstruction>& cfs, uint32_t count)
{
    const uint32_t n = std::min<uint32_t>(count, uint32_t(cfs.size()));
    std::vector<std::vector<uint32_t>> next(n);
    std::vector<uint32_t> incoming(n, 0);
    for (uint32_t k = 0; k < n; ++k)
    {
        const auto op = cfs[k].opcode;
        if (op == ControlFlowOpcode::LoopStart || op == ControlFlowOpcode::LoopEnd ||
            op == ControlFlowOpcode::CondCall || op == ControlFlowOpcode::Return)
            return false;
        const bool falls = op != ControlFlowOpcode::ExecEnd &&
                           !(op == ControlFlowOpcode::CondJmp && cfs[k].condJmp.isUnconditional);
        if (falls && k + 1 < n)
            next[k].push_back(k + 1);
        if (op == ControlFlowOpcode::CondJmp)
        {
            const uint32_t target = uint32_t(cfs[k].condJmp.address);
            if (target >= n)
                return false;  // a jump the graph cannot follow: not proven
            if (target != k + 1)
                next[k].push_back(target);
        }
        for (uint32_t s : next[k])
            ++incoming[s];
    }
    std::vector<uint32_t> ready;
    for (uint32_t k = 0; k < n; ++k)
        if (incoming[k] == 0)
            ready.push_back(k);
    uint32_t placed = 0;
    while (!ready.empty())
    {
        const uint32_t k = ready.back();
        ready.pop_back();
        ++placed;
        for (uint32_t s : next[k])
            if (--incoming[s] == 0)
                ready.push_back(s);
    }
    return placed == n;
}

// renut-ultimate (port 475): RENUT_RECOMP_ACYCLIC_REORDER=0 in the environment, an acyclic shader the structurizer
// rejects goes to the switch(pc) state machine, as before.
static bool AcyclicReorderOn()
{
    static const bool on = [] { const char* v = std::getenv("RENUT_RECOMP_ACYCLIC_REORDER"); return !(v && v[0] == '0'); }();
    return on;
}

static void SpliceOutlinedBranches(std::vector<ControlFlowInstruction>& cfs)
{
    const uint32_t n = uint32_t(cfs.size());
    for (uint32_t pass = 0; pass < n; ++pass)
    {
        std::vector<int32_t> bodyLoop(n, -1);
        std::vector<uint32_t> loopEndAt(n, 0);
        {
            std::vector<uint32_t> stack;
            for (uint32_t i = 0; i < n; ++i)
            {
                if (cfs[i].opcode == ControlFlowOpcode::LoopStart)
                {
                    if (!stack.empty())
                        bodyLoop[i] = int32_t(stack.back());
                    stack.push_back(i);
                }
                else if (cfs[i].opcode == ControlFlowOpcode::LoopEnd)
                {
                    if (stack.empty())
                        return;
                    const uint32_t ls = stack.back();
                    stack.pop_back();
                    loopEndAt[ls] = i;
                    bodyLoop[i] = int32_t(ls);
                }
                else if (!stack.empty())
                {
                    bodyLoop[i] = int32_t(stack.back());
                }
            }
            if (!stack.empty())
                return;
        }

        bool spliced = false;
        for (uint32_t c = 0; c < n && !spliced; ++c)
        {
            if (cfs[c].opcode != ControlFlowOpcode::CondJmp ||
                cfs[c].condJmp.isUnconditional ||
                cfs[c].condJmp.direction)
                continue;

            const int32_t loopId = bodyLoop[c];
            if (loopId < 0)
                continue;
            const uint32_t le = loopEndAt[uint32_t(loopId)];
            const uint32_t t = uint32_t(cfs[c].condJmp.address);
            if (!(c < le && le < t && t < n))
                continue;
            if (cfs[t - 1].opcode != ControlFlowOpcode::ExecEnd)
                continue;

            uint32_t uFound = n;
            uint32_t mFound = 0;
            for (uint32_t u = t; u < n; ++u)
            {
                if (cfs[u].opcode == ControlFlowOpcode::CondJmp && cfs[u].condJmp.isUnconditional)
                {
                    const uint32_t target = uint32_t(cfs[u].condJmp.address);
                    if (c < target && target <= le && bodyLoop[target] == loopId)
                    {
                        uFound = u;
                        mFound = target;
                        break;
                    }
                }
            }
            if (uFound >= n)
                continue;

            // Require single-entry [t, uFound] (via c -> t) with balanced loops and self-contained inner jumps.
            bool safe = true;
            uint32_t coldLoopDepth = 0;
            for (uint32_t k = t; k < uFound && safe; ++k)
            {
                const auto op = cfs[k].opcode;
                if (op == ControlFlowOpcode::CondCall || op == ControlFlowOpcode::Return)
                    safe = false;
                else if (op == ControlFlowOpcode::LoopStart)
                    ++coldLoopDepth;
                else if (op == ControlFlowOpcode::LoopEnd)
                {
                    if (coldLoopDepth == 0)
                        safe = false;
                    else
                        --coldLoopDepth;
                    if (uint32_t(cfs[k].loopEnd.address) < t || uint32_t(cfs[k].loopEnd.address) > uFound)
                        safe = false;
                }
                else if (op == ControlFlowOpcode::CondJmp)
                {
                    const uint32_t tgt = uint32_t(cfs[k].condJmp.address);
                    if (tgt < t || tgt > uFound)
                        safe = false;
                }
            }
            if (coldLoopDepth != 0)
                safe = false;

            for (uint32_t k = 0; k < n && safe; ++k)
            {
                if ((k >= t && k <= uFound) || k == c)
                    continue;
                const auto op = cfs[k].opcode;
                if (op == ControlFlowOpcode::CondCall || op == ControlFlowOpcode::Return)
                    safe = false;
                else if (op == ControlFlowOpcode::CondJmp)
                {
                    const uint32_t tgt = uint32_t(cfs[k].condJmp.address);
                    if (tgt >= t && tgt <= uFound)
                        safe = false;
                }
                else if (op == ControlFlowOpcode::LoopEnd)
                {
                    const uint32_t tgt = uint32_t(cfs[k].loopEnd.address);
                    if (tgt >= t && tgt <= uFound)
                        safe = false;
                }
            }
            if (!safe)
                continue;

            // Splice [t..uFound] directly after c: [0..c] + [t..uFound] + [c+1..mFound-1] + [mFound..t-1] + [uFound+1..n-1].
            const uint32_t coldLen = uFound - t + 1;
            const uint32_t uNew = c + coldLen;
            std::vector<uint32_t> remap(n + 1, n);
            for (uint32_t i = 0; i <= c; ++i)
                remap[i] = i;
            for (uint32_t i = c + 1; i < t; ++i)
                remap[i] = i + coldLen;
            for (uint32_t i = t; i <= uFound; ++i)
                remap[i] = (c + 1) + (i - t);
            for (uint32_t i = uFound + 1; i < n; ++i)
                remap[i] = i;

            std::vector<ControlFlowInstruction> reordered(n);
            for (uint32_t i = 0; i < n; ++i)
                reordered[remap[i]] = cfs[i];

            for (uint32_t newIdx = 0; newIdx < n; ++newIdx)
            {
                auto& cf = reordered[newIdx];
                if (newIdx == c)
                {
                    cf.condJmp.condition ^= 1;
                    cf.condJmp.address = uNew + 1;
                    cf.condJmp.direction = 0;
                }
                else if (newIdx == uNew)
                {
                    cf.condJmp.address = remap[mFound];
                    cf.condJmp.direction = 0;
                }
                else if (cf.opcode == ControlFlowOpcode::CondJmp)
                {
                    const uint32_t oldTgt = uint32_t(cf.condJmp.address);
                    if (oldTgt <= n)
                    {
                        const uint32_t newTgt = remap[oldTgt];
                        cf.condJmp.address = newTgt;
                        cf.condJmp.direction = (newTgt <= newIdx) ? 1u : 0u;
                    }
                }
                else if (cf.opcode == ControlFlowOpcode::LoopEnd)
                {
                    const uint32_t oldTgt = uint32_t(cf.loopEnd.address);
                    if (oldTgt <= n)
                        cf.loopEnd.address = remap[oldTgt];
                }
            }

            cfs = std::move(reordered);
            spliced = true;
        }
        if (!spliced)
            break;
    }
}
#endif

static constexpr std::pair<DeclUsage, size_t> INTERPOLATORS[] =
{
    { DeclUsage::TexCoord, 0 },
    { DeclUsage::TexCoord, 1 },
    { DeclUsage::TexCoord, 2 },
    { DeclUsage::TexCoord, 3 },
    { DeclUsage::TexCoord, 4 },
    { DeclUsage::TexCoord, 5 },
    { DeclUsage::TexCoord, 6 },
    { DeclUsage::TexCoord, 7 },
    { DeclUsage::TexCoord, 8 },
    { DeclUsage::TexCoord, 9 },
    { DeclUsage::TexCoord, 10 },
    { DeclUsage::TexCoord, 11 },
    { DeclUsage::TexCoord, 12 },
    { DeclUsage::TexCoord, 13 },
    { DeclUsage::TexCoord, 14 },
    { DeclUsage::TexCoord, 15 },
    { DeclUsage::Color, 0 },
    { DeclUsage::Color, 1 },
#ifdef RENUT_RECOMP
    // N&B also passes vectors through NORMAL/TANGENT/BINORMAL interpolators.
    { DeclUsage::Normal, 0 },
    { DeclUsage::Normal, 1 },
    { DeclUsage::Normal, 2 },
    { DeclUsage::Tangent, 0 },
    { DeclUsage::Binormal, 0 },
    // katamari-nx (2026-10-30): Beautiful Katamari's shaders also pass the fog interpolator (oFog0 / iFog0: two of the
    // first PC run's captures did not compile without it). Last, so every interpolator before it keeps its location.
    { DeclUsage::Fog, 0 },
    // halo3-nx (tools/halo3_shader_usages.py): 2 vertex shaders and 1 pixel shader pass a vector through POSITION2.
    { DeclUsage::Position, 2 },
    // ssasr-nx (2026-11-25): Sonic & SEGA All-Stars Racing's shaders pass a vector through POSITION1 (286 pixel shaders read
    // iPosition1, 22 vertex shaders write oPosition1: the first PC build's DXC errors). Last, so every interpolator before
    // it keeps its location.
#if RENUT_INTERPOLATOR_POSITION1  // renut-ultimate: opt-in (renut_interpolators.h, since port 1108; the geometry shaders too)
    { DeclUsage::Position, 1 },
#endif
    // nfsmw-nx (2026-12-02; the 287's NFSMW_RECOMP): Need for Speed: Most Wanted's shaders pass COLOR2-COLOR5 (28 of its
    // 152 shaders read iColor2-3 or write oColor2-5). Last, so every interpolator before them keeps its location; the
    // host geometry shaders (shaders/host/*_gs.hlsl) pass them under the same define.
#ifdef RENUT_INTERPOLATOR_COLOR2_5
    { DeclUsage::Color, 2 },
    { DeclUsage::Color, 3 },
    { DeclUsage::Color, 4 },
    { DeclUsage::Color, 5 },
#endif
    // Port 576 (pgr4-nx, 2026-12-04): Project Gotham Racing 4's shaders pass a vector through TANGENT1 (vertex shaders
    // write oTangent1, pixel shaders read iTangent1). Last, so every interpolator before it keeps its location. Opt-in
    // (renut_interpolators.h, which the host geometry shaders read too).
#if RENUT_INTERPOLATOR_TANGENT1
    { DeclUsage::Tangent, 1 },
#endif
    // Port 609 (kanelynch-nx, 2026-12-05): COLOR2-4, last (renut_interpolators.h; the geometry shaders pass them too).
#if RENUT_INTERPOLATOR_COLOR2_4
    { DeclUsage::Color, 2 },
    { DeclUsage::Color, 3 },
    { DeclUsage::Color, 4 },
#endif
#endif
};

static constexpr std::string_view TEXTURE_DIMENSIONS[] = 
{
    "2D",
    "3D", 
    "Cube" 
};

static FetchDestinationSwizzle getDestSwizzle(uint32_t dstSwizzle, uint32_t index)
{
    return FetchDestinationSwizzle((dstSwizzle >> (index * 3)) & 0x7);
}

void ShaderRecompiler::printDstSwizzle(uint32_t dstSwizzle, bool operand)
{
    for (size_t i = 0; i < 4; i++)
    {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle >= FetchDestinationSwizzle::X && swizzle <= FetchDestinationSwizzle::W)
            out += SWIZZLES[operand ? uint32_t(swizzle) : i];
    }
}

void ShaderRecompiler::printDstSwizzle01(uint32_t dstRegister, uint32_t dstSwizzle)
{
    for (size_t i = 0; i < 4; i++)
    {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle == FetchDestinationSwizzle::Zero)
        {
            indent();
            println("r{}.{} = 0.0;", dstRegister, SWIZZLES[i]);
        }
        else if (swizzle == FetchDestinationSwizzle::One)
        {
            indent();
            println("r{}.{} = 1.0;", dstRegister, SWIZZLES[i]);
        }
    }
}

// Port 1140 (clos2-nx, jetstrike94's 59a2f6039, from its Dragon Age II port, 2026-12-26): a dot product's lanes always in one
// order. The Xenos adds the products of a DP2 / DP3 / DP4 at once, so the order the compiler wrote them in does not show; a
// host's dot adds them one after another and rounds each time, so dp4(r.wzxy, 1) and dp4(r.zxyw, 1) can differ in the last bit.
// Dragon Age II sums a vertex's four bone weights in one order in its depth pass's shader and in another in its colour pass's:
// the positions differed and beards failed LESSEQUAL against their own depth. Neither `precise` (port 684) nor GLSL's invariant
// can help: the expressions are different ones.
// A constant's lanes decide (a matrix row's x, y, z, w mean the same in every shader; the register's do not: one shader keeps
// the position in xyz, another in yzw). A constant with one lane for all (a plain sum: dp4(r, 1)): the lanes of the vertex fetch
// the register still holds, else the register's. Two temporaries or two constants: as written.
// Off unless RENUT_RECOMP_DOT_ORDER=1 in the translator's environment: the console's own sum is neither order, so this only makes
// two shaders of one mesh agree (it is for a game whose passes flicker against each other), and it changes the text, hence the
// DKSH keys, of most vertex shaders.
static bool DotOrder() {
    static const bool on = [] {
        const char* v = std::getenv("RENUT_RECOMP_DOT_ORDER");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
using FetchedLanes = std::array<std::array<uint8_t, 4>, 128>;
// The lanes a fetch leaves in its register: 1 to 4 for x to w (a vertex fetch's), 0 for anything else.
static void NoteFetchedLanes(FetchedLanes& fetched, uint32_t dstRegister, uint32_t dstSwizzle, bool vertex) {
    if (!DotOrder())
        return;
    for (uint32_t i = 0; i < 4; i++) {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle != FetchDestinationSwizzle::Keep)
            fetched[dstRegister & 0x7F][i] = vertex && swizzle <= FetchDestinationSwizzle::W ? uint8_t(uint32_t(swizzle) + 1) : uint8_t(0);
    }
}

#ifdef RENUT_RECOMP
// Port 1201 (fh1-nx, KazekiKitten: 24 of its tyre and morph vertex shaders read floor(the element just fetched) as the
// vertex index: half a tyre, or a beam to the horizon): the index of a fetch that reads memory. A mini fetch whose index
// register was written since its full fetch reads the copy the full fetch kept. The text's order says so where control only
// goes forward; else (a loop, a state machine, blocks put in another order) a mini in another control flow instruction
// than its full fetch always reads the copy, which is the hardware's latch and right in every case.
std::string ShaderRecompiler::fetchIndexText(const VertexFetchInstruction& instr)
{
    const VertexFetchInstruction& full = lastFullVertexFetch;
    if (MiniLatchOn() && instr.isMiniFetch && fullFetchCount != 0 &&
        (fullIndexOverwritten || (currentCf != fullFetchCf && !forwardOnly)))
    {
        latchedFetches.insert(fullFetchCount);
        ++miniFetchesLatched;
        return "renutFetchIndex";
    }
    return fmt::format("r{}.{}", uint32_t(full.srcRegister), SWIZZLES[full.srcSwizzle]);
}

// Port 1201: an instruction wrote register 'reg' ('writes': the component the last full fetch indexed by is among what it
// wrote; 'relative': the register is known only at run time).
void ShaderRecompiler::noteIndexWrites(uint32_t reg, bool relative, bool writes)
{
    if (writes && (relative || reg == lastFullVertexFetch.srcRegister))
        fullIndexOverwritten = true;
}
#endif

void ShaderRecompiler::recompile(const VertexFetchInstruction& instr, uint32_t address)
{
#ifdef RENUT_RECOMP
    NoteFetchedLanes(fetchedLanes, instr.dstRegister, instr.dstSwizzle, true);  // port 1140
    if (!instr.isMiniFetch)
    {
        // Port 1201: this fetch's latch, under the fetch's own predicate (a full fetch that does not run leaves the older
        // address latched on the hardware too). The line is put in at the end, if a mini fetch reads it.
        fullIndexOverwritten = false;
        fullFetchCf = currentCf;
        ++fullFetchCount;
        out += fmt::format("/*renut fetch index {}*/", fullFetchCount);
        fetchLatches.push_back(std::string(indentation, '\t') +
            (instr.isPredicated ? (instr.predicateCondition ? "if (p0) " : "if (!p0) ") : "") +
            fmt::format("renutFetchIndex = r{}.{};\n", uint32_t(instr.srcRegister), SWIZZLES[instr.srcSwizzle]));
        lastFullVertexFetch = instr;
        // Only a fetch whose constant, stride and format are in the microcode can read memory:
        // shaders bound to a declaration get theirs patched in by D3DVertexShader_Bind (zeros
        // here), and take their elements from the input layout.
        const bool baked = instr.stride != 0 && instr.format != 0;
        const bool byVertexIndex = instr.srcRegister == 0 && instr.srcSwizzle == 0 && !vertexIndexOverwritten;
        lastFullFetchBaked = baked;
        lastFullFetchByVertexIndex = !baked || byVertexIndex;
        lastFullFetchBoundByOtherIndex = !baked && !byVertexIndex;
        // vivapinata-nx (2026-11-03): a fetch by r1.y or r1.z only reads a tessellated list's control points.
        if (instr.srcRegister == 1 && (instr.srcSwizzle == 1 || instr.srcSwizzle == 2))
            fetchesControlPoints = true;
    }

    // A bound declaration's element read by another index: the input layout cannot deliver it,
    // and the microcode has no format or stride for vfetchMemory. vfetchBound reads the element
    // as the host describes it from the declaration, per input (the input's slot in vertexInputs).
    if (auto element = vertexElements.find(address);
        lastFullFetchBoundByOtherIndex && element != vertexElements.end())
    {
        const VertexFetchInstruction& full = lastFullVertexFetch;
        size_t inputIndex = 0;
        while (inputIndex < vertexInputs.size() &&
            !(vertexInputs[inputIndex].usage == uint8_t(element->second.usage) &&
                vertexInputs[inputIndex].usageIndex == uint8_t(element->second.usageIndex)))
            ++inputIndex;
        if (inputIndex == vertexInputs.size())
        {
            VertexInput input{};
            input.usage = uint8_t(element->second.usage);
            input.usageIndex = uint8_t(element->second.usageIndex);
            input.fetchIndex = uint8_t(full.constIndex * 3 + full.constIndexSelect);
            input.offsetDwords = uint16_t(instr.offset);
            vertexInputs.push_back(input);
        }

        if (inputIndex < MAX_BOUND_FETCHES)
        {
            vertexInputs[inputIndex].flags |= 4;

            std::string sourceSwizzle;
            for (size_t i = 0; i < 4; i++)
            {
                const auto swizzle = getDestSwizzle(instr.dstSwizzle, i);
                if (swizzle >= FetchDestinationSwizzle::X && swizzle <= FetchDestinationSwizzle::W)
                    sourceSwizzle += SWIZZLES[uint32_t(swizzle)];
            }

            if (instr.isPredicated)
            {
                indent();
                println("if ({}p0)", instr.predicateCondition ? "" : "!");
                indent();
                out += "{\n";
                ++indentation;
            }

            if (!sourceSwizzle.empty())
            {
                indent();
                print("r{}.", instr.dstRegister);
                printDstSwizzle(instr.dstSwizzle, false);
                // pgr3-nx (2026-12-02): the slot by boundFetchIndex (shader_common.h), a constant where the type word is.
                println(" = vfetchBound(g_BoundFetch({0}), g_VertexFetchSlot(boundFetchIndex(g_BoundFetch({0}))), {1}, {2}, {3}, {4}).{5};",
                    inputIndex, fetchIndexText(instr), full.isIndexRounded ? "true" : "false",  // port 1201
                    instr.signedRfModeAll ? "true" : "false", int32_t(instr.expAdjust), sourceSwizzle);
            }

            printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);

            if (instr.isPredicated)
            {
                --indentation;
                indent();
                out += "}\n";
            }
            return;
        }
        fmt::println(stderr, "vfetch by computed index from bound input {} beyond the {} described",
            inputIndex, MAX_BOUND_FETCHES);
    }

    // Baked microcode can fetch two elements under one semantic: Kazooie's feather layer reads its
    // 8_8_8_8 bone weights and its signed 2_10_10_10 normal both as TEXCOORD0, each at its own
    // offset. The input layout has one element per semantic, the first fetch's (vertexInputs), so
    // a later fetch of the semantic at another offset or in another format would read that one.
    bool otherElementOfSemantic = false;
    if (auto element = vertexElements.find(address); element != vertexElements.end() && lastFullFetchBaked)
    {
        for (const VertexInput& existing : vertexInputs)
        {
            otherElementOfSemantic |= !(existing.flags & 4) &&
                existing.usage == uint8_t(element->second.usage) &&
                existing.usageIndex == uint8_t(element->second.usageIndex) &&
                (existing.offsetDwords != uint16_t(instr.offset) || existing.format != uint8_t(instr.format));
        }
    }

    // Not a per-vertex stream attribute the input layout provides: no vertex element for this
    // fetch (bone/instance data read with a computed index, or a stream read by vertex index in a
    // shader without a vertex declaration), a vertex element fetched by an index other than the
    // vertex index (meshes instanced by index arithmetic), or another element of a semantic (above).
    // It reads the host's per-draw copy of the buffer the fetch constant describes (see
    // vfetchMemory in shader_common.h).
    if (vertexElements.find(address) == vertexElements.end() || !lastFullFetchByVertexIndex ||
        otherElementOfSemantic)
    {
        std::string sourceSwizzle;
        for (size_t i = 0; i < 4; i++)
        {
            const auto swizzle = getDestSwizzle(instr.dstSwizzle, i);
            if (swizzle >= FetchDestinationSwizzle::X && swizzle <= FetchDestinationSwizzle::W)
                sourceSwizzle += SWIZZLES[uint32_t(swizzle)];
        }

        if (instr.isPredicated)
        {
            indent();
            println("if ({}p0)", instr.predicateCondition ? "" : "!");
            indent();
            out += "{\n";
            ++indentation;
        }

        if (!sourceSwizzle.empty())
        {
            const VertexFetchInstruction& full = lastFullVertexFetch;
            const uint32_t fetchIndex = full.constIndex * 3 + full.constIndexSelect;
            if (fetchIndex >= 64)
                vertexFetchMemoryMask |= 1u << (fetchIndex - 64);
            else
                fmt::println(stderr, "vfetch from constant {} outside the vertex fetch range", fetchIndex);
            indent();
            print("r{}.", instr.dstRegister);
            printDstSwizzle(instr.dstSwizzle, false);
            println(" = vfetchMemory(g_VertexFetchSlot({}), {}, {}, {}, {}, {}, {}, {}, {}, {}).{};",
                full.constIndex * 3 + full.constIndexSelect, fetchIndexText(instr),  // port 1201
                full.isIndexRounded ? "true" : "false", int32_t(instr.offset), uint32_t(full.stride),
                uint32_t(instr.format), instr.formatCompAll ? "true" : "false", instr.numFormatAll ? "true" : "false",
                instr.signedRfModeAll ? "true" : "false", int32_t(instr.expAdjust), sourceSwizzle);
        }

        printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);

        if (instr.isPredicated)
        {
            --indentation;
            indent();
            out += "}\n";
        }
        return;
    }
#endif

    if (instr.isPredicated)
    {
        indent();
        println("if ({}p0)", instr.predicateCondition ? "" : "!");

        indent();
        out += "{\n";
        ++indentation;
    }

    indent();
    print("r{}.", instr.dstRegister);
    printDstSwizzle(instr.dstSwizzle, false);

    out += " = ";

    auto findResult = vertexElements.find(address);
    assert(findResult != vertexElements.end());

#if defined(RENUT_RECOMP)
    // The host input layout already delivers decoded float4 elements. Record the element as the
    // fetch describes it (mini fetches take the constant and stride of the last full fetch).
    {
        const VertexFetchInstruction& full = instr.isMiniFetch ? lastFullVertexFetch : instr;
        VertexInput input{};
        input.usage = uint8_t(findResult->second.usage);
        input.usageIndex = uint8_t(findResult->second.usageIndex);
        input.fetchIndex = uint8_t(full.constIndex * 3 + full.constIndexSelect);
        input.format = uint8_t(instr.format);
        input.flags = uint8_t((instr.formatCompAll ? 1 : 0) | (instr.numFormatAll ? 2 : 0));
        input.strideDwords = uint8_t(full.stride);
        input.offsetDwords = uint16_t(instr.offset);
        bool known = false;
        for (const VertexInput& existing : vertexInputs)
            known |= existing.usage == input.usage && existing.usageIndex == input.usageIndex;
        if (!known)
            vertexInputs.push_back(input);
    }
#elif defined(REBLUE_RECOMP)
    // Wrap each 16-bit-packed semantic in swapFloats (per-usage mask); TEXCOORD also runs sintTexcoord for raw-int bindings.
    switch (findResult->second.usage)
    {
    case DeclUsage::Normal:
        specConstantsMask |= SPEC_CONSTANT_R11G11B10_NORMAL;
        print("tfetchR11G11B10(swapFloats(g_SwappedNormals, ");
        break;
    case DeclUsage::Tangent:
        specConstantsMask |= SPEC_CONSTANT_R11G11B10_NORMAL;
        print("tfetchR11G11B10(swapFloats(g_SwappedTangents, ");
        break;
    case DeclUsage::Binormal:
        specConstantsMask |= SPEC_CONSTANT_R11G11B10_NORMAL;
        print("tfetchR11G11B10(swapFloats(g_SwappedBinormals, ");
        break;
    case DeclUsage::BlendWeight:
        print("swapFloats(g_SwappedBlendWeights, ");
        break;
    case DeclUsage::TexCoord:
        print("sintTexcoord(g_SintTexcoords, swapFloats(g_SwappedTexcoords, ");
        break;
    case DeclUsage::Position:
        print("swapFloats(g_SwappedPositions, ");
        break;
    }
#else
    switch (findResult->second.usage)
    {
    case DeclUsage::Normal:
    case DeclUsage::Tangent:
    case DeclUsage::Binormal:
        specConstantsMask |= SPEC_CONSTANT_R11G11B10_NORMAL;
        print("tfetchR11G11B10(");
        break;

    case DeclUsage::TexCoord:
        print("tfetchTexcoord(g_SwappedTexcoords, ");
        break;
    }
#endif

    print("i{}{}", USAGE_VARIABLES[uint32_t(findResult->second.usage)], uint32_t(findResult->second.usageIndex));

#if defined(RENUT_RECOMP)
#elif defined(REBLUE_RECOMP)
    switch (findResult->second.usage)
    {
    case DeclUsage::Normal:
    case DeclUsage::Tangent:
    case DeclUsage::Binormal:
        print(", {}))", uint32_t(findResult->second.usageIndex));
        break;

    case DeclUsage::TexCoord:
        print(", {}), {})", uint32_t(findResult->second.usageIndex),
              uint32_t(findResult->second.usageIndex));
        break;

    case DeclUsage::BlendWeight:
    case DeclUsage::Position:
        print(", {})", uint32_t(findResult->second.usageIndex));
        break;
    }
#else
    switch (findResult->second.usage)
    {
    case DeclUsage::Normal:
    case DeclUsage::Tangent:
    case DeclUsage::Binormal:
        out += ')';
        break;

    case DeclUsage::TexCoord:
        print(", {})", uint32_t(findResult->second.usageIndex));
        break;
    }
#endif

    out += '.';
    printDstSwizzle(instr.dstSwizzle, true);

    out += ";\n";

    printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);

    if (instr.isPredicated)
    {
        --indentation;
        indent();
        out += "}\n";
    }
}

void ShaderRecompiler::recompile(const TextureFetchInstruction& instr, bool bicubic)
{
#ifdef RENUT_RECOMP
    textureFetchMask |= 1u << (instr.constIndex & 31);
    // tekken6-nx (2026-11-25, Azazel's crystal body): the fetch constants this shader samples as cubes, in shaderFlags
    // bits 4.. (SHADER_FLAG_CUBE_SHIFT; kShaderFlagCubeShift in renut's shader_cache.h). A game can bind a 2D texture
    // to a cube fetch (Xenos then reads the face's coordinates on the one image); the renderer gives such a slot a cube
    // made of the 2D texture.
    if (instr.dimension == TextureDimension::TextureCube && instr.opcode != FetchOpcode::SetTextureLod &&
        instr.constIndex < 28)
        shaderFlags |= 1u << (SHADER_FLAG_CUBE_SHIFT + instr.constIndex);
    if (instr.dimension == TextureDimension::TextureCube)
        hasCubeFetch = true;  // vivapinata-nx (2026-11-03): see CUBE_OP_PLACEHOLDER
    if (!isPixelShader && instr.opcode != FetchOpcode::SetTextureLod &&
        !(RegGradientsOn() && (instr.opcode == FetchOpcode::SetTextureGradientsHorz ||
                               instr.opcode == FetchOpcode::SetTextureGradientsVert)) &&
        instr.dstRegister == 0)
        vertexIndexOverwritten = true;  // see recompile(const AluInstruction&)
    // vivapinata-nx (2026-11-03, census): a fetch that names its own filters (3: as the fetch constant says). The host's sampler
    // comes from the fetch constant alone, so this says which shaders that gets wrong.
    if (instr.opcode == FetchOpcode::TextureFetch && (instr.magFilter != 3 || instr.minFilter != 3 || instr.mipFilter != 3))
        fetchFilterCensus += fmt::format(" t{}:{}{}{}", uint32_t(instr.constIndex), uint32_t(instr.magFilter),
            uint32_t(instr.minFilter), uint32_t(instr.mipFilter));
    // vivapinata-nx (2026-11-03, census): a fetch whose LOD is not simply the computed one (xenia 8a64861: computed, register and
    // bias LODs add up). The translator takes the register LOD as absolute and ignores the bias and an off computed LOD.
    if (instr.opcode == FetchOpcode::TextureFetch && (!instr.useCompLod || instr.useRegLod || instr.lodBias != 0))
        fetchLodCensus += fmt::format(" t{}:c{}r{}b{}", uint32_t(instr.constIndex), uint32_t(instr.useCompLod),
            uint32_t(instr.useRegLod), int32_t(instr.lodBias));

    if (instr.opcode != FetchOpcode::SetTextureLod)
        NoteFetchedLanes(fetchedLanes, instr.dstRegister, instr.dstSwizzle, false);  // port 1140

    // setTexLOD stores the LOD that following useRegLod fetches sample at.
    if (instr.opcode == FetchOpcode::SetTextureLod)
    {
        indent();
        if (instr.isPredicated)
            print("if ({}p0) ", instr.predCondition ? "" : "!");
        println("lod = r{}.{};", instr.srcRegister, SWIZZLES[instr.srcSwizzle & 0x3]);
        return;
    }

    // Port 916: setGradientsH / setGradientsV store the explicit gradients a following useRegGradients fetch samples with.
    if (RegGradientsOn() &&
        (instr.opcode == FetchOpcode::SetTextureGradientsHorz || instr.opcode == FetchOpcode::SetTextureGradientsVert))
    {
        usesRegGradients = true;
        indent();
        if (instr.isPredicated)
            print("if ({}p0) ", instr.predCondition ? "" : "!");
        print("{} = r{}.", instr.opcode == FetchOpcode::SetTextureGradientsHorz ? "gradH" : "gradV", instr.srcRegister);
        for (size_t i = 0; i < 3; i++)
            out += SWIZZLES[(instr.srcSwizzle >> (i * 2)) & 0x3];
        out += ";\n";
        return;
    }
#endif

#ifdef RENUT_RECOMP
    // renut-ultimate port 890 (ncaa14-nx 14df6486, 2026-12-08; finding 10, the jersey numbers): getGradients writes the
    // screen-space gradients of its source's first two components, (ddx(s.x), ddy(s.x), ddx(s.y), ddy(s.y)), coarse, as
    // Xenia's translators do (sdk/.../dxbc_translator_fetch.cpp, spirv_translator_fetch.cpp); zeros in a vertex shader (no
    // derivatives there). Before it was not translated and its destination kept what the register held (a shader that
    // fades by 1 - sat(|gradient| sum) got its texture coordinates in place of the gradients: faint numbers).
    // RENUT_RECOMP_GRADIENTS=0 in the translator's environment leaves it out, as before. Only the written components
    // are assigned; the constant 0 / 1 swizzles of the destination are written as for the other fetches.
    static const bool gradients = [] { const char* v = std::getenv("RENUT_RECOMP_GRADIENTS"); return !(v && v[0] == '0'); }();
    if (instr.opcode == FetchOpcode::GetTextureGradients && gradients)
    {
        if (instr.isPredicated)
        {
            indent();
            println("if ({}p0)", instr.predCondition ? "" : "!");
        }
        indent();
        out += "{\n";
        ++indentation;
        indent();
        print("float2 gradSrc = r{}.", instr.srcRegister);
        for (size_t i = 0; i < 2; i++)
            out += SWIZZLES[((instr.srcSwizzle >> (i * 2))) & 0x3];
        out += ";\n";
        indent();
        if (isPixelShader)
            out += "float4 grad = float4(ddx_coarse(gradSrc.x), ddy_coarse(gradSrc.x), ddx_coarse(gradSrc.y), ddy_coarse(gradSrc.y));\n";
        else
            out += "float4 grad = float4(0.0, 0.0, 0.0, 0.0);\n";
        bool any = false;
        for (size_t i = 0; i < 4; i++)
        {
            const auto swizzle = getDestSwizzle(instr.dstSwizzle, i);
            any = any || (swizzle >= FetchDestinationSwizzle::X && swizzle <= FetchDestinationSwizzle::W);
        }
        if (any)
        {
            indent();
            print("r{}.", instr.dstRegister);
            printDstSwizzle(instr.dstSwizzle, false);
            out += " = grad.";
            printDstSwizzle(instr.dstSwizzle, true);
            out += ";\n";
        }
        printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);
        --indentation;
        indent();
        out += "}\n";
        return;
    }
#endif

    if (instr.opcode != FetchOpcode::TextureFetch && instr.opcode != FetchOpcode::GetTextureWeights
#ifdef RENUT_RECOMP
        && !(instr.opcode == FetchOpcode::GetTextureComputedLod && isPixelShader)
#endif
        )
        return;

    if (instr.isPredicated)
    {
        indent();
        println("if ({}p0)", instr.predCondition ? "" : "!");

        indent();
        out += "{\n";
        ++indentation;
    }

    auto printSrcRegister = [&](size_t componentCount)
        {
            print("r{}.", instr.srcRegister);

            for (size_t i = 0; i < componentCount; i++)
                out += SWIZZLES[((instr.srcSwizzle >> (i * 2))) & 0x3];
        };

    std::string constName;
    const char* constNamePtr = nullptr;
#ifdef UNLEASHED_RECOMP
    bool subtractFromOne = false;
#endif

    auto findResult = samplers.find(instr.constIndex);
    if (findResult != samplers.end())
    {
        constNamePtr = findResult->second;

    #ifdef UNLEASHED_RECOMP
        subtractFromOne = hasMtxPrevInvViewProjection && strcmp(constNamePtr, "sampZBuffer") == 0;
    #endif
    }
    else
    {
        constName = fmt::format("s{}", instr.constIndex);
        constNamePtr = constName.c_str();
    }

#ifdef UNLEASHED_RECOMP
    if (instr.constIndex == 0 && instr.dimension == TextureDimension::Texture2D)
    {
        indent();
        print("pixelCoord = getPixelCoord({}_Texture2DDescriptorIndex, ", constNamePtr);
        printSrcRegister(2);
        out += ");\n";
    }
#endif

#ifdef REBLUE_RECOMP
    // Stashed before the fetch statement: the kernel reuses UV registers as
    // fetch destinations (r6.y = tfetch2D(..., r6.yw)).
    const bool shadowTap = hasShadowTexture && !instr.isPredicated &&
        instr.opcode == FetchOpcode::TextureFetch &&
        instr.dimension == TextureDimension::Texture2D &&
        strcmp(constNamePtr, "ShadowTexture") == 0 &&
        instr.offsetX == 0 && instr.offsetY == 0 && shadowTapUVCount < 8;
    if (shadowTap)
    {
        indent();
        print("shadowTapUV[{}] = ", shadowTapUVCount);
        printSrcRegister(2);
        out += ";\n";
    }
#endif

    indent();
    print("r{}.", instr.dstRegister);
    printDstSwizzle(instr.dstSwizzle, false);

    out += " = ";
    switch (instr.opcode)
    {
    case FetchOpcode::TextureFetch:
    {
    #ifdef UNLEASHED_RECOMP
        if (subtractFromOne)
            out += "1.0 - ";
    #endif

        out += "tfetch";
        break;
    }
    case FetchOpcode::GetTextureWeights:
    {
        out += "getWeights";
        break;
    }
#ifdef RENUT_RECOMP
    case FetchOpcode::GetTextureComputedLod:
    {
        out += "getCompTexLod";
        break;
    }
#endif
    }

    std::string_view dimension;
    uint32_t componentCount = 0;

    switch (instr.dimension)
    {
    case TextureDimension::Texture1D:
    #ifdef RENUT_RECOMP
        // No 1D descriptor heap: the host uploads 1D textures as 2D with a height of 1.
        dimension = "2D";
    #else
        dimension = "1D";
    #endif
        componentCount = 1;
        break;
    case TextureDimension::Texture2D:
        dimension = "2D";
        componentCount = 2;
        break;
    case TextureDimension::Texture3D:
        dimension = "3D";
        componentCount = 3;
        break;
    case TextureDimension::TextureCube:
        dimension = "Cube";
        componentCount = 3;
        break;
    }

    out += dimension;

#ifdef UNLEASHED_RECOMP
    if (bicubic)
        out += "Bicubic";
#endif

#ifdef RENUT_RECOMP
    // Port 417 (2026-11-30; sleeping-dogs-nx v1.0.3's Xenos LOD rules, github.com/BanhMi93P/sleeping-dogs-nx 85306b04; the
    // user: closer to the 360, on by default): a pixel shader fetch with useCompLod samples the computed LOD plus the
    // register LOD (useRegLod) plus the instruction's bias in 16ths (SampleBias; xenia 8a64861: they add up), for every
    // dimension; any other fetch samples an explicit LOD, the register's or 0, plus the bias (SampleLevel). Before, a
    // register LOD was taken as absolute even with useCompLod, a pixel shader fetch without useCompLod used the computed
    // LOD, and only a 2D fetch without a register LOD took its bias. RENUT_RECOMP_XENOS_LOD=0 (environment, at the
    // shader translation) keeps those rules. A game whose shaders it changes builds its DKSH cache again.
    static const bool xenosLod = [] { const char* v = std::getenv("RENUT_RECOMP_XENOS_LOD"); return !(v && v[0] == '0'); }();
    const bool isTextureFetch = instr.opcode == FetchOpcode::TextureFetch;
    const bool useCompLod = isPixelShader && instr.useCompLod;
    // Port 916: register gradients stand in for the computed ones only; a fetch with an explicit (register) LOD keeps it, as
    // on Xenos, where use_register_gradients matters only with use_computed_lod (hardened at the merge).
    const bool explicitGrad = RegGradientsOn() && isTextureFetch && instr.useRegGradients && instr.useCompLod;
    if (explicitGrad)
        usesRegGradients = true;
    const bool explicitLod = !explicitGrad && (xenosLod ? (isTextureFetch && !useCompLod)
                                                        : (isTextureFetch && (!isPixelShader || instr.useRegLod)));
    // vivapinata-nx (2026-11-03): a fetch's own LOD bias, in 16ths, added to the computed LOD (xenia 8a64861). Its ground
    // layers (0F8483A3 and three more) ask for +2 on one texture; without it those stones were speckled with mips too sharp.
    const bool biasedLod = !explicitGrad && (xenosLod ? (isTextureFetch && useCompLod && (instr.useRegLod || instr.lodBias != 0))
                                                      : (isTextureFetch && isPixelShader && !instr.useRegLod && instr.useCompLod &&
                                                         instr.lodBias != 0 && instr.dimension == TextureDimension::Texture2D));
    if (explicitGrad)
        out += "Grad";
    else if (explicitLod)
        out += "Level";
    else if (biasedLod)
        out += "Bias";
#endif

#ifdef RENUT_RECOMP
    // vivapinata-nx (2026-11-03): a fetch can name its own filters over the fetch constant's: this game's ground reads its
    // 129x129 height and density map (a point fetch constant) with linear ones. The host's sampler word is the fetch constant's;
    // each sampler slot has its variants in the slots after it (render/textures.cpp SamplerSlotUncached), and the shader adds
    // the variant's number. The combinations this game's shaders have: mag, min, mip (0 point, 1 linear, 3 as the constant).
    uint32_t samplerVariant = 0;
    if (instr.opcode == FetchOpcode::TextureFetch)
    {
        const uint32_t filters = instr.magFilter << 4 | instr.minFilter << 2 | instr.mipFilter;
        switch (filters)
        {
        case 1u << 4 | 1u << 2 | 3u: samplerVariant = 1; break;
        case 0u << 4 | 0u << 2 | 3u: samplerVariant = 2; break;
        case 0u: samplerVariant = 3; break;
        case 1u << 4 | 1u << 2 | 0u: samplerVariant = 4; break;
        case 3u << 4 | 3u << 2 | 3u: break;
        default:
            fetchFilterCensus += " (not handled)";
            break;
        }
    }
    if (samplerVariant != 0)
        print("({0}_Texture{1}DescriptorIndex, ({0}_SamplerDescriptorIndex + {2}), ", constNamePtr, dimension, samplerVariant);  // no suffix: tools/renut_early_alpha.py parses this
    else
#endif
    print("({0}_Texture{1}DescriptorIndex, {0}_SamplerDescriptorIndex, ", constNamePtr, dimension);
#ifdef RENUT_RECOMP
    // texCoordDenorm fetches address texels rather than normalized coordinates.
    if (instr.dimension == TextureDimension::Texture1D)
    {
        if (instr.texCoordDenorm)
            print("texelToUV1D({}_Texture2DDescriptorIndex, ", constNamePtr);
        else
            out += "float2(";
        printSrcRegister(1);
        out += instr.texCoordDenorm ? ")" : ", 0.5)";
    }
    else if (instr.texCoordDenorm && instr.dimension != TextureDimension::TextureCube)
    {
        print("texelToUV{0}({1}_Texture{0}DescriptorIndex, ", dimension, constNamePtr);
        printSrcRegister(componentCount);
        out += ')';
    }
    else
#endif
    printSrcRegister(componentCount);

    switch (instr.dimension)
    {
#ifdef RENUT_RECOMP
    case TextureDimension::Texture1D:
        print(", float2({}, 0.0)", instr.offsetX * 0.5f);
        break;
    case TextureDimension::Texture3D:
        print(", float3({}, {}, {})", instr.offsetX * 0.5f, instr.offsetY * 0.5f, instr.offsetZ * 0.5f);
        break;
#endif
    case TextureDimension::Texture2D:
        print(", float2({}, {})", instr.offsetX * 0.5f, instr.offsetY * 0.5f);
        break;
    case TextureDimension::TextureCube:
        out += ", cubeMapData";
        break;
    }

#ifdef RENUT_RECOMP
    if (explicitGrad)
    {
        // Port 916: the stored gradients, in normalized units when the fetch's coordinates are texel ones, scaled by the
        // register LOD and the instruction's bias as Xenos does (2^lod, 2^bias).
        std::string gradScale;
        if (instr.useRegLod && instr.lodBias != 0)
            gradScale = fmt::format(" * exp2(lod + {:.4f})", instr.lodBias * 0.0625f);
        else if (instr.useRegLod)
            gradScale = " * exp2(lod)";
        else if (instr.lodBias != 0)
            gradScale = fmt::format(" * exp2({:.4f})", instr.lodBias * 0.0625f);

        auto printGradVec = [&](const char* varName)
        {
            out += ", ";
            if (instr.dimension == TextureDimension::Texture1D)
            {
                if (instr.texCoordDenorm)
                    print("(float2({}.x, 0.0) / float2(getTexture2DSize({}_Texture2DDescriptorIndex).x, 1.0))", varName, constNamePtr);
                else
                    print("float2({}.x, 0.0)", varName);
            }
            else if (instr.dimension == TextureDimension::Texture2D)
            {
                if (instr.texCoordDenorm)
                    print("({}.xy / getTexture2DSize({}_Texture2DDescriptorIndex))", varName, constNamePtr);
                else
                    print("{}.xy", varName);
            }
            else if (instr.dimension == TextureDimension::Texture3D)
            {
                if (instr.texCoordDenorm)
                    print("({} / getTexture3DSize({}_Texture3DDescriptorIndex))", varName, constNamePtr);
                else
                    out += varName;
            }
            else
            {
                out += varName;
            }
            out += gradScale;
        };
        printGradVec("gradH");
        printGradVec("gradV");
    }
    else if (xenosLod && (explicitLod || biasedLod))
    {
        // Port 417: the register LOD and the instruction's bias add up (explicit: the level; computed: the bias).
        const bool hasBias = instr.lodBias != 0;
        if (instr.useRegLod && hasBias)
            print(", lod + ({:.4f})", instr.lodBias * 0.0625f);
        else if (instr.useRegLod)
            out += ", lod";
        else if (hasBias)
            print(", {:.4f}", instr.lodBias * 0.0625f);
        else
            out += ", 0.0";
    }
    else
    {
        if (explicitLod)
            out += instr.useRegLod ? ", lod" : ", 0.0";
        if (biasedLod)
            print(", {:.4f}", instr.lodBias * 0.0625f);
    }
#endif

    out += ").";

    printDstSwizzle(instr.dstSwizzle, true);

    out += ";\n";

    printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);

#ifdef REBLUE_RECOMP
    if (hasShadowTexture)
    {
        for (size_t i = 0; i < 4; i++)
        {
            if (getDestSwizzle(instr.dstSwizzle, i) <= FetchDestinationSwizzle::One)
                shadowTapSlots.erase(uint32_t(instr.dstRegister * 4 + i));
        }
        if (shadowTap)
        {
            for (size_t i = 0; i < 4; i++)
            {
                if (getDestSwizzle(instr.dstSwizzle, i) == FetchDestinationSwizzle::X)
                    shadowTapSlots[uint32_t(instr.dstRegister * 4 + i)] = shadowTapUVCount;
            }
            ++shadowTapUVCount;
        }
    }
#endif

    if (instr.isPredicated)
    {
        --indentation;
        indent();
        out += "}\n";
    }
}

// Port 590 (upstream ReXGlue SDK v0.13.0 189b0f1, after Xenia canary 3a44f20; off by default): RENUT_TRANSCENDENTAL_BITS=N
// (1-22; upstream's 21) in the translator's environment rounds the results of the transcendental scalar ops (EXP, LOG,
// LOGC, RCP*, RSQ*, SQRT; not SIN / COS, as upstream) to N mantissa bits (shader_common.h's renutRoundMantissa), defining
// RENUT_TRANSCENDENTAL_TRUNCATE_BITS ahead of shader_common.h. The Xenos' own precision is not known, and it changes nearly
// every shader (a package and DKSH cache made again): for a port whose picture differs from the 360's around such
// results. Unset, empty, 0 or out of range: 0 (off), every shader's text as before.
static uint32_t TranscendentalTruncateBits() {
    static const uint32_t bits = [] {
        const char* v = std::getenv("RENUT_TRANSCENDENTAL_BITS");
        if (v == nullptr || v[0] == '\0')
            return 0u;
        char* end = nullptr;
        const unsigned long n = std::strtoul(v, &end, 10);
        if (end == v || *end != '\0' || n < 1 || n > 22)
            return 0u;
        return uint32_t(23 - n);
    }();
    return bits;
}
static std::string_view RoundOpen() { return TranscendentalTruncateBits() ? "renutRoundMantissa(" : ""; }
static std::string_view RoundClose() { return TranscendentalTruncateBits() ? ")" : ""; }

// asura-nx (v1.0.0): scalar LOG / LOGC and RSQ / RSQC of |x| ("avoid NaN on negative log2/inversesqrt inputs", "matching
// D3D9 LOG/RSQ"; not checked against the Xenos). Off unless ASURA_LOG_RSQ_ABS=1 in the translator's environment: every
// shader's text as before.
static bool AsuraLogRsqAbs() {
    static const bool on = [] {
        const char* v = std::getenv("ASURA_LOG_RSQ_ABS");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}

// dmc_devil-nx (517b4928, DMC-11: "XenosRecomp omitted AluVectorOpcode::KillEq, KillGt, KillGe, KillNe, and Dst from the
// 4-lane mask = 0b1111; path ... breaking decal/blood pixel kills during combat"). The Xenos' vector kills compare all
// four components (kill if any src0.c op src1.c), whatever the write mask; the translator took the operands' lanes from
// the write mask, so a kill that writes nothing (mask 0) compared only x. DST (1, src0.y * src1.y, src0.z, src1.w) needs
// whole operands too; its result is then swizzled to the written lanes (the port assigned the whole vector, which takes
// the wrong lanes for a mask like .yw). Only shaders with such a kill or DST change (their GLSL, hence their DKSH keys: the
// variants are compiled again or come from a cache built from the new package).
// Port 1139 (clos2-nx, jetstrike94's 751b5d556, 2026-12-26): on unless DMC_RECOMP_KILL_LANES=0 in the translator's
// environment (every shader's text as before port 343). Port 343 left it off only because it came in with the rule that a
// port changes no shader's text by itself; nothing was found wrong with it. The rule is the Xenos': the SDK's own
// translators (sdk/src/graphics/format/ucode.cpp: kill_eq/gt/ge/ne need 0b1111 of both operands, whatever is written; dst
// 0b0110 and 0b1010). 464 of Castlevania: Lords of Shadow 2's 5,818 shaders end a projected light at its four edges with
// one KILLGT 0 > (u, v, 1 - u, 1 - v) that writes nothing: with x alone the light went on past three of them, a straight
// line across floor and characters (seen gone on its PC, emulator and console). tools/tests/xenos_recomp_alu_test.py.
static bool DmcKillAllLanes() {
    static const bool on = [] {
        const char* v = std::getenv("DMC_RECOMP_KILL_LANES");
        return v == nullptr || v[0] != '0';
    }();
    return on;
}

// Port 481 (2026-12-02; sleeping-dogs-nx v1.0.4, 19a80fbc, its building and environment shadows,
// ps_A8E99F60C55F32F0): an export whose scalar half writes some of the vector half's lanes keeps only the other lanes
// for the vector result (the cut below, port 175), but the vector operands' default lanes followed the uncut mask, so
// `oC0.zw = ` was given the operands' first two lanes (r0.xy * ...) instead of z and w (r0.yz * r0.xx): HLSL keeps
// the leading components of a longer value. On unless SD_RECOMP_EXPORT_SPLIT_LANES=0 in the translator's environment
// (0: every shader's text as before). Only shaders with such an export change; each one is named on stderr
// (renut_export_split_census).
static bool SdExportSplitLanes() {
    static const bool on = [] {
        const char* v = std::getenv("SD_RECOMP_EXPORT_SPLIT_LANES");
        return !(v != nullptr && v[0] == '0');
    }();
    return on;
}

// Port 612 (f3-nx v1.0.2, YottaImoto/F3NX 5c276b60, its shader_recompiler.cpp of 2026-12-07; Xenia's translators,
// spirv_shader_translator_alu.cpp / dxbc_shader_translator_alu.cpp): the Xenos multiplies as Shader Model 3 does, 0 times
// anything is 0, infinity and NaN included, in MUL, MAD, DP2ADD / DP3 / DP4 (each product), MULs, MUL_PREV, MULsc and
// MUL_PREV2. The plain IEEE products gave NaN where the console gives 0: a zero vector normalised (0 * rsq(0) = 0 * inf)
// drew Fallout 3's faces black and its blur spread them. MUL_PREV2 (pow's middle step, log -> mul -> exp) also gives
// -FLT_MAX as the Xenos does when the previous result is -FLT_MAX or not finite, or src.b is not finite or <= 0. An operand
// times itself keeps its plain form (0 * 0 = 0, inf * inf = inf).
// The translator writes renutXMul(a, b) and renutXDot(a, b) (shader_common.h). For deko3d they are the plain product and
// dot, and uam compiles every float multiply with Maxwell's own form of the rule (FMUL.FMZ / FFMA.FMZ, uam patch 14,
// renut_deko3d_uam_mul_zero_wins): no instruction more and the GLSL as before (F3NX's selects grew Katamari's package
// 8.2 % and cost a compare and a select a product). Elsewhere (Vulkan's SPIR-V, D3D12's DXIL: no such mode) the compare
// and select. RENUT_RECOMP_XENOS_MUL in the translator's environment: unset (or anything else) that; "select" the compare
// and select for deko3d too (RENUT_XENOS_MUL_SELECT ahead of shader_common.h: for a uam without patch 14); "0" the plain
// IEEE products everywhere, every shader's text as before.
enum class XenosMulMode { kOff, kMacros, kSelect };
static XenosMulMode XenosMul_Mode() {
    static const XenosMulMode mode = [] {
        const char* v = std::getenv("RENUT_RECOMP_XENOS_MUL");
        if (v != nullptr && v[0] == '0')
            return XenosMulMode::kOff;
        if (v != nullptr && std::string_view(v) == "select")
            return XenosMulMode::kSelect;
        return XenosMulMode::kMacros;
    }();
    return mode;
}
static bool XenosMulOn() { return XenosMul_Mode() != XenosMulMode::kOff; }

// The product a * b in the Xenos' rule (a plain product for a == b or with the switch off).
static std::string XenosMul(const std::string& a, const std::string& b) {
    if (!XenosMulOn() || a == b)
        return fmt::format("{} * {}", a, b);
    return fmt::format("renutXMul({}, {})", a, b);
}

// Port 1140 (DotOrder above): the lanes of both operands of a dot product put in one order, the pairs kept.
static void OrderDotLanes(std::string& a, std::string& b, const FetchedLanes& fetched) {
    if (!DotOrder())
        return;
    // An operand ends in ".<lanes>" or ".<lanes>)" (abs): where its lanes start, and how many.
    const auto lanes = [](const std::string& s, size_t& at) -> size_t {
        const size_t dot = s.rfind('.');
        if (dot == std::string::npos)
            return 0;
        at = dot + 1;
        size_t n = 0;
        while (at + n < s.size() && std::string_view("xyzw").find(s[at + n]) != std::string_view::npos)
            ++n;
        const size_t end = at + n;
        return end == s.size() || (end + 1 == s.size() && s[end] == ')') ? n : 0;
    };
    // A temporary: r<number>, behind its sign and abs (0 characters: a constant).
    const auto temporary = [](const std::string& s) -> size_t {
        size_t k = !s.empty() && s[0] == '-' ? 1 : 0;
        if (s.compare(k, 4, "abs(") == 0)
            k += 4;
        return k + 1 < s.size() && s[k] == 'r' && s[k + 1] >= '0' && s[k + 1] <= '9' ? k + 1 : 0;
    };
    size_t atA = 0, atB = 0;
    const size_t n = lanes(a, atA), registerA = temporary(a), registerB = temporary(b);
    if (n < 2 || n > 4 || lanes(b, atB) != n || (registerA != 0) == (registerB != 0))
        return;
    std::string& temp = registerA ? a : b;
    std::string& constant = registerA ? b : a;
    const size_t atTemp = registerA ? atA : atB, atConstant = registerA ? atB : atA;
    const std::string tempLanes = temp.substr(atTemp, n), constantLanes = constant.substr(atConstant, n);
    std::string by = constantLanes;
    if (constantLanes.find_first_not_of(constantLanes[0]) == std::string::npos) {
        by = tempLanes;
        const auto& from = fetched[size_t(std::atoi(temp.c_str() + (registerA ? registerA : registerB))) & 0x7F];
        std::string fetchLanes;
        for (const char c : tempLanes)
            if (const uint8_t lane = from[c == 'w' ? 3 : c - 'x'])
                fetchLanes += "xyzw"[lane - 1];
        if (fetchLanes.size() == n)
            by = fetchLanes;
    }
    const auto index = [](char c) { return c == 'w' ? 3 : c - 'x'; };
    std::array<size_t, 4> order{ 0, 1, 2, 3 };
    // An insertion sort: at most four, equal lanes keep their order.
    for (size_t i = 1; i < n; ++i)
        for (size_t k = i; k > 0 && index(by[order[k]]) < index(by[order[k - 1]]); --k)
            std::swap(order[k], order[k - 1]);
    for (size_t i = 0; i < n; ++i) {
        temp[atTemp + i] = tempLanes[order[i]];
        constant[atConstant + i] = constantLanes[order[i]];
    }
}

// dot(a, b) in the Xenos' rule, each product's (a plain dot for a == b).
static std::string XenosDot(std::string a, std::string b, const FetchedLanes& fetched) {
    OrderDotLanes(a, b, fetched);
    if (!XenosMulOn() || a == b)
        return fmt::format("dot({}, {})", a, b);
    return fmt::format("renutXDot({}, {})", a, b);
}

void ShaderRecompiler::recompile(const AluInstruction& instr)
{
#ifdef RENUT_RECOMP
    // A write to r0.x replaces the vertex index (see vertexIndexOverwritten). Export instructions
    // write both results to the export register instead.
    if (!isPixelShader && !instr.exportData &&
        ((instr.vectorDest == 0 && !instr.vectorDestRelative && (instr.vectorWriteMask & 1) != 0) ||
            (instr.scalarDest == 0 && !instr.scalarDestRelative && (instr.scalarWriteMask & 1) != 0)))
        vertexIndexOverwritten = true;

    // oDepth is a float SV_Depth: only the X lane of a depth export exists.
    if (isPixelShader && instr.exportData && ExportRegister(instr.vectorDest) == ExportRegister::PSDepth &&
        ((instr.vectorWriteMask | instr.scalarWriteMask) & ~0b1u) != 0)
    {
        AluInstruction depthInstr = instr;
        depthInstr.vectorWriteMask &= 0b1;
        depthInstr.scalarWriteMask &= 0b1;
        recompile(depthInstr);
        return;
    }
#endif

    // Port 1140: what the operands hold, and the lanes this instruction writes (read before it, its own results after).
    const FetchedLanes fetchedBefore = fetchedLanes;
    if (DotOrder() && !instr.exportData)
    {
        if ((instr.vectorDestRelative && instr.vectorWriteMask != 0) || (instr.scalarDestRelative && instr.scalarWriteMask != 0))
            fetchedLanes = {};
        for (size_t i = 0; i < 4; i++)
        {
            if ((instr.vectorWriteMask >> i) & 1)
                fetchedLanes[instr.vectorDest][i] = 0;
            if ((instr.scalarWriteMask >> i) & 1)
                fetchedLanes[instr.scalarDest][i] = 0;
        }
    }

    if (instr.isPredicated)
    {
        indent();
        println("if ({}p0)", instr.predicateCondition ? "" : "!");

        indent(); 
        out += "{\n";
        ++indentation;
    }

    enum
    {
        VECTOR_0,
        VECTOR_1,
        VECTOR_2,
        SCALAR_0,
        SCALAR_1,
        SCALAR_CONSTANT_0,
        SCALAR_CONSTANT_1
    };

    // Port 481 (SdExportSplitLanes above): declared before op, which reads it by reference, so the export's cut further
    // down reaches the vector operands' default lanes; op's calls before the cut see the whole mask, as before.
    uint32_t vectorWriteMask = instr.vectorWriteMask;
    const bool exportSplitLanes = SdExportSplitLanes();

#ifdef RENUT_RECOMP
    // laneMask selects vector operand lanes explicitly instead of following the write mask.
    auto op = [&](size_t operand, uint32_t laneMask = 0)
#else
    auto op = [&](size_t operand)
#endif
        {
            size_t reg = 0;
            size_t swizzle = 0;
            bool select = true;
            bool negate = false;
            bool abs = false;

            switch (operand)
            {
            case SCALAR_CONSTANT_0:
                reg = instr.src3Register;
                swizzle = instr.src3Swizzle;
                select = false;
                negate = instr.src3Negate;
                abs = instr.absConstants;
                break;

            case SCALAR_CONSTANT_1:
                reg = (uint32_t(instr.scalarOpcode) & 1) | (instr.src3Select << 1) | (instr.src3Swizzle & 0x3C);
                swizzle = instr.src3Swizzle;
                select = true;
                negate = instr.src3Negate;
                abs = instr.absConstants;
                break;

            default:
                switch (operand)
                {
                case VECTOR_0:
                    reg = instr.src1Register;
                    swizzle = instr.src1Swizzle;
                    select = instr.src1Select;
                    negate = instr.src1Negate;
                    break;
                case VECTOR_1:
                    reg = instr.src2Register;
                    swizzle = instr.src2Swizzle;
                    select = instr.src2Select;
                    negate = instr.src2Negate;
                    break;
                case VECTOR_2:
                case SCALAR_0:
                case SCALAR_1:
                    reg = instr.src3Register;
                    swizzle = instr.src3Swizzle;
                    select = instr.src3Select;
                    negate = instr.src3Negate;
                    break;
                }

                if (select)
                {
                    abs = (reg & 0x80) != 0;
                    reg &= 0x3F;
                }
                else
                {
                    abs = instr.absConstants;
                }

                break;
            }

            std::string regFormatted;

            if (select)
            {
                regFormatted = fmt::format("r{}", reg);
            }
#ifdef RENUT_RECOMP
            else
            {
                // An ALU instruction reads at most two constants: its two relative flags go to its
                // first and second constant operand, counted in operand order.
                uint32_t constantsBefore = 0;
                if (operand > VECTOR_0 && !instr.src1Select)
                    ++constantsBefore;
                if (operand > VECTOR_1 && !instr.src2Select)
                    ++constantsBefore;
                const bool relative = constantsBefore == 0 ? instr.const0Relative : instr.const1Relative;
                const char* offset = relative ? (instr.constAddressRegisterRelative ? " + a0" : " + aL") : "";

                auto findResult = float4Constants.find(reg);
                const bool literal = !relative && literalConstants.count(reg) != 0;
                // Everything else reads the register file; an indexed read may reach any register.
                if (relative)
                {
                    std::fill(std::begin(floatConstants), std::end(floatConstants), ~0u);
                    if (literalConstants.count(reg) != 0)
                        indexedLiteralBases.insert(reg);
                }
                else if (!literal)
                    floatConstants[(reg & 0xFF) / 32] |= 1u << (reg % 32);

                if (literal)
                {
                    regFormatted = fmt::format("c{}", reg);
                }
                else if (findResult != float4Constants.end() && findResult->second->registerCount > 1)
                {
                    regFormatted = fmt::format("{}({}{})", reinterpret_cast<const char*>(constantTableData + findResult->second->name),
                        reg - findResult->second->registerIndex, offset);
                }
                else if (findResult != float4Constants.end() && !relative)
                {
                    regFormatted = reinterpret_cast<const char*>(constantTableData + findResult->second->name);
                }
                else
                {
                    // Most N&B shaders have no constant table: read the register file directly.
                    regFormatted = fmt::format("g_C({}{})", reg, offset);
                }
            }
#else
            else
            {
                auto findResult = float4Constants.find(reg);
                if (findResult != float4Constants.end())
                {
                    const char* constantName = reinterpret_cast<const char*>(constantTableData + findResult->second->name);
                    if (findResult->second->registerCount > 1)
                    {
                    #ifdef UNLEASHED_RECOMP
                        if (hasMtxProjection && strcmp(constantName, "g_MtxProjection") == 0)
                        {
                            regFormatted = fmt::format("(iterationIndex == 0 ? mtxProjectionReverseZ[{0}] : mtxProjection[{0}])",
                                reg - findResult->second->registerIndex);
                        }
                        else
                    #endif
                        {
                            regFormatted = fmt::format("{}({}{})", constantName,
                                reg - findResult->second->registerIndex, instr.const0Relative ? (instr.constAddressRegisterRelative ? " + a0" : " + aL") : "");
                        }
                    }
                    else
                    {
                        assert(!instr.const0Relative && !instr.const1Relative);
                        regFormatted = constantName;
                    }
                }
                else
                {
                    assert(!instr.const0Relative && !instr.const1Relative);
                    regFormatted = fmt::format("c{}", reg);
                }
            }
#endif

            std::string result;

            if (negate)
                result += '-';

            if (abs)
                result += "abs(";

            result += regFormatted;
            result += '.';

            switch (operand)
            {
            case VECTOR_0:
            case VECTOR_1:
            case VECTOR_2:
            {
                uint32_t mask;

#ifdef RENUT_XENOS_XMUL
                // nfsmw-nx (the 285's xmul): the per-component products (Dp too) ask for one lane at a time.
                if (laneMask != 0)
                    mask = laneMask;
                else
#endif
                switch (instr.vectorOpcode)
                {
                case AluVectorOpcode::Dp2Add:
                    mask = (operand == VECTOR_2) ? 0b1 : 0b11;
                    break;

                case AluVectorOpcode::Dp3:
                    mask = 0b111;
                    break;

                case AluVectorOpcode::Dp4:
                case AluVectorOpcode::Max4:
                    mask = 0b1111;
                    break;

                default:
                #ifdef RENUT_RECOMP
                    if (laneMask != 0)
                    {
                        mask = laneMask;
                        break;
                    }
                #endif
                {
                    // Port 481: the mask the destination keeps (an export's cut), or the instruction's when off.
                    const uint32_t lanes = exportSplitLanes ? vectorWriteMask : instr.vectorWriteMask;
                    mask = lanes != 0 ? lanes : 0b1;
                    break;
                }
                }

                for (size_t i = 0; i < 4; i++)
                {
                    if ((mask >> i) & 0x1)
                        result += SWIZZLES[((swizzle >> (i * 2)) + i) & 0x3];
                }

                break;
            }

            case SCALAR_0:
            case SCALAR_CONSTANT_0:
                result += SWIZZLES[((swizzle >> 6) + 3) & 0x3];
                break;

            case SCALAR_1:
            case SCALAR_CONSTANT_1:
                result += SWIZZLES[swizzle & 0x3];
                break;
            }

            if (abs)
                result += ")";

            return result;
        };

    // dmc_devil-nx (DMC_RECOMP_KILL_LANES, DmcKillAllLanes above): a vector kill's operands with all four lanes. Off:
    // killLanes 0, op's own default, so the operands follow the write mask as before.
#ifdef RENUT_RECOMP
    const uint32_t killLanes = DmcKillAllLanes() ? 0b1111u : 0u;
#define DMC_KILL_OP(operand) op(operand, killLanes)
#else
#define DMC_KILL_OP(operand) op(operand)
#endif
    switch (instr.vectorOpcode)
    {
    case AluVectorOpcode::KillEq:
        shaderFlags |= SHADER_FLAG_PIXEL_KILL;  // banjo-nx (banjo_gpu_depth_only): the four vector kills
        indent();
        // banjo-nx: select, not ?: (HLSL 2021 short-circuits ?:, DXC writes a branch NAK keeps); same values.
        println("clip(select(any({} == {}), -1.0, 1.0));", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
        break;
    
    case AluVectorOpcode::KillGt:
        shaderFlags |= SHADER_FLAG_PIXEL_KILL;
        indent();
        println("clip(select(any({} > {}), -1.0, 1.0));", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
        break;
    
    case AluVectorOpcode::KillGe:
        shaderFlags |= SHADER_FLAG_PIXEL_KILL;
        indent();
        println("clip(select(any({} >= {}), -1.0, 1.0));", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
        break;
    
    case AluVectorOpcode::KillNe:
        shaderFlags |= SHADER_FLAG_PIXEL_KILL;
        indent();
        println("clip(select(any({} != {}), -1.0, 1.0));", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
        break;
    }

    bool closeIfBracket = false;

    std::string_view exportRegister;
    if (instr.exportData)
    {
        if (isPixelShader)
        {
            switch (ExportRegister(instr.vectorDest))
            {
            case ExportRegister::PSColor0:
                exportRegister = "oC0";
                break;        
            case ExportRegister::PSColor1:
                exportRegister = "oC1";
                break;        
            case ExportRegister::PSColor2:
                exportRegister = "oC2";
                break;            
            case ExportRegister::PSColor3:
                exportRegister = "oC3";
                break;           
            case ExportRegister::PSDepth:
                shaderFlags |= SHADER_FLAG_PIXEL_DEPTH;  // banjo-nx (banjo_gpu_depth_only)
                exportRegister = "oDepth";
                break;
            }
        }
        else
        {
            switch (ExportRegister(instr.vectorDest))
            {
            case ExportRegister::VSPosition:
                exportRegister = "oPos";

            #ifdef UNLEASHED_RECOMP
                if (hasMtxProjection)
                {
                    indent();
                    out += "if ((g_SpecConstants() & SPEC_CONSTANT_REVERSE_Z) == 0 || iterationIndex == 0)\n";
                    indent();
                    out += "{\n";
                    ++indentation;

                    closeIfBracket = true;
                }
            #endif

                break;

        #ifdef RENUT_RECOMP
            // Point size has no host equivalent. Memexport (N&B's vertex-to-memory passes): eA
            // and eM# are locals, and each eM# write stores through memExport (shader_common.h).
            case ExportRegister::VSPointSizeEdgeFlagKillVertex:
                exportRegister = "oPts";
                if (((instr.vectorWriteMask | instr.scalarWriteMask) & 0b100) != 0)
                    hasVertexKill = true;
                break;
            case ExportRegister::ExportAddress:
            {
                exportRegister = "eA";
                // The stream constant is the last operand of the multiply-add that writes eA (see
                // memExportConstants), read directly: the first or second constant operand, by the
                // constants before it, without its relative flag.
                const uint32_t constantsBefore = (instr.src1Select ? 0u : 1u) + (instr.src2Select ? 0u : 1u);
                const bool streamRelative = constantsBefore == 0 ? instr.const0Relative : instr.const1Relative;
                if (instr.vectorOpcode == AluVectorOpcode::Mad && !instr.src3Select && !streamRelative &&
                    literalConstants.count(instr.src3Register) == 0)
                {
                    memExportConstants[(instr.src3Register & 0xFF) / 32] |= 1u << (instr.src3Register % 32);
                }
                else
                {
                    fmt::println(stderr, "eA not written from a stream constant register (opcode {})",
                        uint32_t(instr.vectorOpcode));
                }
                break;
            }
            case ExportRegister::ExportData0:
                exportRegister = "eM0";
                break;
            case ExportRegister::ExportData1:
                exportRegister = "eM1";
                break;
            case ExportRegister::ExportData2:
                exportRegister = "eM2";
                break;
            case ExportRegister::ExportData3:
                exportRegister = "eM3";
                break;
            case ExportRegister::ExportData4:
                exportRegister = "eM4";
                break;
        #endif

            default:
            {
                // dishonored-nx (2026-10-29): a vertex shader may export to an interpolator register its table does
                // not list (Dishonored's vs_d89d5e1d550db316 has no table at all and writes o0): the assert, and a
                // crash in release builds, before. The register's TEXCOORD (what a pixel shader without a table of
                // its own reads it as); past 15, a scratch output.
                auto findResult = interpolators.find(instr.vectorDest);
                if (findResult == interpolators.end())
                {
                    fmt::println(stderr, "vertex export to interpolator register {} the shader does not list",
                        uint32_t(instr.vectorDest));
                    findResult = interpolators.emplace(uint32_t(instr.vectorDest), instr.vectorDest < 16
                        ? fmt::format("oTexCoord{}", uint32_t(instr.vectorDest)) : std::string("oUnused")).first;
                }
                exportRegister = findResult->second;
                break;
            }
            }
        }
    }

#ifdef RENUT_RECOMP
    const size_t vectorBlockStart = out.size();
#endif

    if (instr.vectorOpcode >= AluVectorOpcode::SetpEqPush && instr.vectorOpcode <= AluVectorOpcode::SetpGePush)
    {
        indent();
        print("p0 = {} == 0.0 && {} ", op(VECTOR_0), op(VECTOR_1));

        switch (instr.vectorOpcode)
        {
        case AluVectorOpcode::SetpEqPush:
            out += "==";
            break;
        case AluVectorOpcode::SetpNePush:
            out += "!=";
            break;
        case AluVectorOpcode::SetpGtPush:
            out += ">";
            break;
        case AluVectorOpcode::SetpGePush:
            out += ">=";
            break;
        }

        out += " 0.0;\n";
    }
    else if (instr.vectorOpcode >= AluVectorOpcode::MaxA)
    {
        indent();
    #ifdef RENUT_RECOMP
        println("a0 = (int)clamp(floor({} + 0.5), -256.0, 255.0);", op(VECTOR_0, 0b1000));
    #else
        println("a0 = (int)clamp(floor(({}).w + 0.5), -256.0, 255.0);", op(VECTOR_0));
    #endif
    }

    // vectorWriteMask: declared before op (port 481).
    // Port 175 (from rehatched-nx, its commit 58ad78b0): an export to a register with no name (not oC0-3 or oDepth)
    // is a plain register write: its masks are not cut, and no '.x = ...' without a name is written.
    if (instr.exportData && !exportRegister.empty())
        vectorWriteMask &= ~instr.scalarWriteMask;
    // Port 481's census: an export cut to fewer lanes whose vector operands now follow the lanes kept.
    if (exportSplitLanes && vectorWriteMask != 0 && vectorWriteMask != instr.vectorWriteMask)
        fprintf(stderr, "renut_export_split_census: %.*s: an export's vector lanes 0x%X of 0x%X (the scalar half writes "
                        "0x%X)\n", int(exportRegister.size()), exportRegister.data(), vectorWriteMask,
                        instr.vectorWriteMask, instr.scalarWriteMask);

#ifdef RENUT_XENOS_XMUL
    // nfsmw-nx (2026-12-02; the 285's xmul, xenos_product.h): every MUL, MAD and DP component as a Xenos product (0 times
    // Inf or NaN is 0), its guard left out where a local proof shows it changes nothing.
    auto product = [&](const std::string& a, const std::string& b, const std::string& c = {})
    {
        return products.Product(xenos_product::Describe(a, productLiterals), xenos_product::Describe(b, productLiterals), c);
    };
    auto vectorProduct = [&](bool add)
    {
        std::string result;
        unsigned count = 0;
        for (unsigned i = 0; i < 4; ++i)
        {
            if (vectorWriteMask & (1u << i))
            {
                if (count++)
                    result += ", ";
                result += product(op(VECTOR_0, 1u << i), op(VECTOR_1, 1u << i), add ? op(VECTOR_2, 1u << i) : "");
            }
        }
        return count == 1 ? result : fmt::format("float{}({})", count, result);
    };
    // The 285's order: x first, then each component added with an FMA.
    auto dotProduct = [&](unsigned count)
    {
        std::string result = product(op(VECTOR_0, 1), op(VECTOR_1, 1));
        for (unsigned i = 1; i < count; ++i)
            result = product(op(VECTOR_0, 1u << i), op(VECTOR_1, 1u << i), result);
        return result;
    };
#endif

#ifdef REBLUE_RECOMP
    // A Sgt/Sge whose sources are ShadowTexture taps re-emits per lane as a
    // filtered compare from the stashed tap UV, turning the guest's binary PCF
    // into hardware-equivalent bilinear PCF. Anything else falls through.
    bool shadowCmpRewritten = false;
    if (vectorWriteMask != 0 && !instr.exportData && hasShadowTexture &&
        (instr.vectorOpcode == AluVectorOpcode::Sgt || instr.vectorOpcode == AluVectorOpcode::Sge) &&
        instr.src1Select && !instr.src1Negate && (instr.src1Register & 0x80) == 0 &&
        instr.src2Select && !instr.src2Negate && (instr.src2Register & 0x80) == 0)
    {
        const uint32_t srcA = instr.src1Register & 0x3F;
        const uint32_t srcB = instr.src2Register & 0x3F;
        bool allTaps = instr.vectorDest != srcA && instr.vectorDest != srcB;
        for (size_t i = 0; i < 4 && allTaps; i++)
        {
            if ((vectorWriteMask >> i) & 0x1)
                allTaps = shadowTapSlots.find(srcA * 4 + (((instr.src1Swizzle >> (i * 2)) + i) & 0x3)) != shadowTapSlots.end();
        }
        if (allTaps)
        {
            for (size_t i = 0; i < 4; i++)
            {
                if (((vectorWriteMask >> i) & 0x1) == 0)
                    continue;
                const uint32_t compA = ((instr.src1Swizzle >> (i * 2)) + i) & 0x3;
                const uint32_t compB = ((instr.src2Swizzle >> (i * 2)) + i) & 0x3;
                indent();
                println("r{}.{} = shadowCmp2D(ShadowTexture_Texture2DDescriptorIndex, shadowTapUV[{}], r{}.{});",
                    instr.vectorDest, SWIZZLES[i], shadowTapSlots[srcA * 4 + compA], srcB, SWIZZLES[compB]);
            }
            shadowCmpRewritten = true;
        }
    }

    if (vectorWriteMask != 0 && !shadowCmpRewritten)
#else
    if (vectorWriteMask != 0)
#endif
    {
        indent();
        if (!exportRegister.empty())
        {
            out += exportRegister;
            out += '.';
        }
        else
        {
            print("r{}.", instr.vectorDest);
        }

        for (size_t i = 0; i < 4; i++)
        {
            if ((vectorWriteMask >> i) & 0x1)
                out += SWIZZLES[i];
        }

        out += " = ";

        if (instr.vectorSaturate)
            out += "saturate(";

        switch (instr.vectorOpcode)
        {
        case AluVectorOpcode::Add:
            print("{} + {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Mul:  // port 612: 0 * anything = 0 (XenosMul)
            out += XenosMul(op(VECTOR_0), op(VECTOR_1));
            break;

        // banjo-nx (2026-10-17, from banjo-nx's translator): the Xenos has no move; the assembler writes MAX dst, src,
        // src (MAXs for the scalar channel), so the library had 38,482 max(a, a) (33,213 in the pixel shaders), which
        // NIR keeps as an operation. max(a, a) == a exactly, NaN and both zeros included (the only cases where IEEE
        // min and max differ), so the operand is written as it is. MaxA's a0 update is handled apart, unchanged.
        case AluVectorOpcode::Max:
        case AluVectorOpcode::MaxA:
        case AluVectorOpcode::Min:
        {
            const std::string a = op(VECTOR_0), b = op(VECTOR_1);
            if (a == b)
                out += a;
            else
                print("{}({}, {})", instr.vectorOpcode == AluVectorOpcode::Min ? "min" : "max", a, b);
            break;
        }

        case AluVectorOpcode::Seq:
            print("{} == {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sgt:
            print("{} > {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sge:
            print("{} >= {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sne:
            print("{} != {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Frc:
            print("frac({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Trunc:
            print("trunc({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Floor:
            print("floor({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Mad:  // port 612: as Mul
            print("{} + {}", XenosMul(op(VECTOR_0), op(VECTOR_1)), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndEq:
            print("select({} == 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndGe:
            print("select({} >= 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndGt:
            print("select({} > 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::Dp4:  // port 612: each product as Mul's (XenosDot)
        case AluVectorOpcode::Dp3:
            out += XenosDot(op(VECTOR_0), op(VECTOR_1), fetchedBefore);
            break;

        case AluVectorOpcode::Dp2Add:
            print("{} + {}", XenosDot(op(VECTOR_0), op(VECTOR_1), fetchedBefore), op(VECTOR_2));
            break;

        case AluVectorOpcode::Cube:
        {
            // Xenos cube takes the direction from src1's swizzled lanes (z, w, x);
            // the canonical emit is src.zzxy which makes this src.xyz, but other
            // compilers emit e.g. src.yyzx (Blue Dragon), so honor the swizzle.
            const uint32_t reg = instr.src1Register & 0x3F;
            const bool srcAbs = (instr.src1Register & 0x80) != 0;
            auto lane = [&](uint32_t i) { return SWIZZLES[((instr.src1Swizzle >> (i * 2)) + i) & 0x3]; };
            // vivapinata-nx (2026-11-03): which helper is decided at the end, by whether the shader has a cube fetch.
            hasCubeOp = true;
            print("{}({}{}r{}.{}{}{}{}{}, cubeMapData)", CUBE_OP_PLACEHOLDER,
                instr.src1Negate ? "-" : "", srcAbs ? "abs(" : "", reg,
                lane(2), lane(3), lane(0), lane(0), srcAbs ? ")" : "");
            break;
        }

        case AluVectorOpcode::Max4:
            print("max4({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::SetpEqPush:
        case AluVectorOpcode::SetpNePush:
        case AluVectorOpcode::SetpGtPush:
        case AluVectorOpcode::SetpGePush:
            print("p0 ? 0.0 : {} + 1.0", op(VECTOR_0));
            break;

        case AluVectorOpcode::KillEq:
            print("any({} == {})", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
            break;

        case AluVectorOpcode::KillGt:
            print("any({} > {})", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
            break;

        case AluVectorOpcode::KillGe:
            print("any({} >= {})", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
            break;

        case AluVectorOpcode::KillNe:
            print("any({} != {})", DMC_KILL_OP(VECTOR_0), DMC_KILL_OP(VECTOR_1));
            break;

        case AluVectorOpcode::Dst:
#ifdef RENUT_RECOMP
            // dmc_devil-nx (DMC_RECOMP_KILL_LANES): whole operands, the result's written lanes taken by name (a write
            // mask of all four is the base's text as it is).
            if (DmcKillAllLanes() && vectorWriteMask != 0b1111)
            {
                std::string lanes;
                for (size_t i = 0; i < 4; i++)
                {
                    if ((vectorWriteMask >> i) & 0x1)
                        lanes += SWIZZLES[i];
                }
#ifdef RENUT_XENOS_XMUL
                ++products.mul[xenos_product::Guard];  // xmul in xdst (shader_common.h)
                print("xdst({}, {}).{}", op(VECTOR_0, 0b1111), op(VECTOR_1, 0b1111), lanes);
#else
                print("dst({}, {}).{}", op(VECTOR_0, 0b1111), op(VECTOR_1, 0b1111), lanes);
#endif
                break;
            }
#endif
#ifdef RENUT_XENOS_XMUL
            ++products.mul[xenos_product::Guard];  // xmul in xdst (shader_common.h)
            print("xdst({}, {})", op(VECTOR_0), op(VECTOR_1));
#else
            print("dst({}, {})", op(VECTOR_0), op(VECTOR_1));
#endif
            break;
        }

        if (instr.vectorSaturate)
            out += ')';

        out += ";\n";
    }

#ifdef REBLUE_RECOMP
    if (hasShadowTexture && vectorWriteMask != 0 && exportRegister.empty())
    {
        for (size_t i = 0; i < 4; i++)
        {
            if ((vectorWriteMask >> i) & 0x1)
                shadowTapSlots.erase(uint32_t(instr.vectorDest * 4 + i));
        }
    }
#endif

#ifdef RENUT_RECOMP
    const size_t scalarBlockStart = out.size();
#endif

    if (instr.scalarOpcode != AluScalarOpcode::RetainPrev)
    {
        if (instr.scalarOpcode >= AluScalarOpcode::SetpEq && instr.scalarOpcode <= AluScalarOpcode::SetpRstr)
        {
            indent();
            out += "p0 = ";

            switch (instr.scalarOpcode)
            {
            case AluScalarOpcode::SetpEq:
                print("{} == 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpNe:
                print("{} != 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpGt:
                print("{} > 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpGe:
                print("{} >= 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpInv:
                print("{} == 1.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpPop:
                print("{} - 1.0 <= 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpClr:
                out += "false";
                break;

            case AluScalarOpcode::SetpRstr:
                print("{} == 0.0", op(SCALAR_0));
                break;
            }

            out += ";\n";
        }

        indent();
        out += "ps = ";
        if (instr.scalarSaturate)
            out += "saturate(";

        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::Adds:
            print("{} + {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::AddsPrev:
            print("{} + ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::Muls:  // port 612: 0 * anything = 0 (XenosMul)
            out += XenosMul(op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::MulsPrev:
            out += XenosMul(op(SCALAR_0), "ps");
            break;

        // Port 612: MUL_PREV2 as the Xenos has it: -FLT_MAX when the previous result is -FLT_MAX or not finite, or src.b is
        // not finite or <= 0; else src.a * ps (0 * anything = 0).
        case AluScalarOpcode::MulsPrev2:
            if (XenosMulOn())
                print("select(or(or(ps == -FLT_MAX, !isfinite(ps)), or(!isfinite({0}), ({0}) <= 0.0)), -FLT_MAX, {1})",
                      op(SCALAR_1), XenosMul(op(SCALAR_0), "ps"));
            else
                print("{} * ps", op(SCALAR_0));
            break;

        // banjo-nx: the scalar move, as above.
        case AluScalarOpcode::Maxs:
        case AluScalarOpcode::MaxAs:
        case AluScalarOpcode::MaxAsf:
        case AluScalarOpcode::Mins:
        {
            const std::string a = op(SCALAR_0), b = op(SCALAR_1);
            if (a == b)
                out += a;
            else
                print("{}({}, {})", instr.scalarOpcode == AluScalarOpcode::Mins ? "min" : "max", a, b);
            break;
        }

        case AluScalarOpcode::Seqs:
            print("{} == 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sgts:
            print("{} > 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sges:
            print("{} >= 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Snes:
            print("{} != 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Frcs:
            print("frac({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Truncs:
            print("trunc({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Floors:
            print("floor({})", op(SCALAR_0));
            break;

        // Port 590 (RENUT_TRANSCENDENTAL_BITS): RoundOpen / RoundClose wrap the result (inside the clamps, as upstream
        // rounds before its infinity fix-ups); empty when off, so the text is as before.
        case AluScalarOpcode::Exp:
            print("{}exp2({}){}", RoundOpen(), op(SCALAR_0), RoundClose());
            break;

        case AluScalarOpcode::Logc:
        case AluScalarOpcode::Log:
            if (AsuraLogRsqAbs())  // asura-nx
                print("clamp({}log2(abs({})){}, FLT_MIN, FLT_MAX)", RoundOpen(), op(SCALAR_0), RoundClose());
            else
                print("clamp({}log2({}){}, FLT_MIN, FLT_MAX)", RoundOpen(), op(SCALAR_0), RoundClose());
            break;

    #ifdef RENUT_RECOMP
        case AluScalarOpcode::Rcpf:
            print("{}rcpf({}){}", RoundOpen(), op(SCALAR_0), RoundClose());
            break;

        case AluScalarOpcode::Rsqf:
            print("{}rsqf({}){}", RoundOpen(), op(SCALAR_0), RoundClose());
            break;
    #endif

        case AluScalarOpcode::Rcpc:
    #ifndef RENUT_RECOMP
        case AluScalarOpcode::Rcpf:
    #endif
        case AluScalarOpcode::Rcp:
            print("clamp({}rcp({}){}, FLT_MIN, FLT_MAX)", RoundOpen(), op(SCALAR_0), RoundClose());
            break;

        case AluScalarOpcode::Rsqc:
    #ifndef RENUT_RECOMP
        case AluScalarOpcode::Rsqf:
    #endif
        case AluScalarOpcode::Rsq:
            if (AsuraLogRsqAbs())  // asura-nx
                print("clamp({}rsqrt(abs({})){}, FLT_MIN, FLT_MAX)", RoundOpen(), op(SCALAR_0), RoundClose());
            else
                print("clamp({}rsqrt({}){}, FLT_MIN, FLT_MAX)", RoundOpen(), op(SCALAR_0), RoundClose());
            break;

        case AluScalarOpcode::Subs:
            print("{} - {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::SubsPrev:
            print("{} - ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpEq:
        case AluScalarOpcode::SetpNe:
        case AluScalarOpcode::SetpGt:
        case AluScalarOpcode::SetpGe:
            out += "select(p0, 0.0, 1.0)";  // banjo-nx: select(), as the kills
            break;

        case AluScalarOpcode::SetpInv:
#if defined(REBLUE_RECOMP) || defined(RENUT_RECOMP)
            // PRED_SETINV: src==1 -> 0, src==0 -> 1, else passthrough.
            print("select({0} == 1.0, 0.0, select({0} == 0.0, 1.0, {0}))", op(SCALAR_0));
#else
            print("{0} == 0.0 ? 1.0 : {0}", op(SCALAR_0));
#endif
            break;

        case AluScalarOpcode::SetpPop:
            print("select(p0, 0.0, {} - 1.0)", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpClr:
            out += "FLT_MAX";
            break;

        case AluScalarOpcode::SetpRstr:
            print("select(p0, 0.0, {})", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsEq:
            print("{} == 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsGt:
            print("{} > 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsGe:
            print("{} >= 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsNe:
            print("{} != 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsOne:
            print("{} == 1.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sqrt:
            print("{}sqrt({}){}", RoundOpen(), op(SCALAR_0), RoundClose());  // port 590
            break;

        case AluScalarOpcode::Mulsc0:  // port 612: 0 * anything = 0 (XenosMul)
        case AluScalarOpcode::Mulsc1:
            out += XenosMul(op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Addsc0:
        case AluScalarOpcode::Addsc1:
            print("{} + {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Subsc0:
        case AluScalarOpcode::Subsc1:
            print("{} - {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Sin:
            print("sin({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Cos:
            print("cos({})", op(SCALAR_0));
            break;
        }

        if (instr.scalarSaturate)
            out += ')';

        out += ";\n";

        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::MaxAs:
            indent();
            println("a0 = (int)clamp(floor({} + 0.5), -256.0, 255.0);", op(SCALAR_0));
            break;     
        case AluScalarOpcode::MaxAsf:
            indent();
            println("a0 = (int)clamp(floor({}), -256.0, 255.0);", op(SCALAR_0));
            break;
        }

    #ifdef RENUT_RECOMP
        // Both halves of an ALU instruction read the pre-instruction registers. If the vector
        // write lands on a component the scalar operation reads, compute ps before it.
        if (!instr.exportData && instr.vectorWriteMask != 0)
        {
            uint32_t readRegister = UINT32_MAX;
            uint32_t readMask = 0;
            if (instr.scalarOpcode >= AluScalarOpcode::Mulsc0 && instr.scalarOpcode <= AluScalarOpcode::Subsc1)
            {
                readRegister = (uint32_t(instr.scalarOpcode) & 1) | (instr.src3Select << 1) | (instr.src3Swizzle & 0x3C);
                readMask = 1u << (instr.src3Swizzle & 0x3);
            }
            else if (instr.src3Select)
            {
                readRegister = instr.src3Register & 0x3F;
                readMask = (1u << (((instr.src3Swizzle >> 6) + 3) & 0x3)) | (1u << (instr.src3Swizzle & 0x3));
            }

            if (readRegister == instr.vectorDest && (instr.vectorWriteMask & readMask) != 0)
            {
                std::string scalarBlock = out.substr(scalarBlockStart);
                out.resize(scalarBlockStart);
                out.insert(vectorBlockStart, scalarBlock);
            }
        }
    #endif
    }

    uint32_t scalarWriteMask = instr.scalarWriteMask;
    if (instr.exportData && !exportRegister.empty())  // port 175
        scalarWriteMask &= ~instr.vectorWriteMask;

    if (scalarWriteMask != 0)
    {
        indent();
        if (!exportRegister.empty())
        {
            out += exportRegister;
            out += '.';
        }
        else
        {
            print("r{}.", instr.scalarDest);
        }

        for (size_t i = 0; i < 4; i++)
        {
            if ((scalarWriteMask >> i) & 0x1)
                out += SWIZZLES[i];
        }

        out += " = ps;\n";
    }

#ifdef REBLUE_RECOMP
    if (hasShadowTexture && scalarWriteMask != 0 && exportRegister.empty())
    {
        for (size_t i = 0; i < 4; i++)
        {
            if ((scalarWriteMask >> i) & 0x1)
                shadowTapSlots.erase(uint32_t(instr.scalarDest * 4 + i));
        }
    }
#endif

    if (instr.exportData && !exportRegister.empty())  // port 175
    {
        uint32_t zeroMask = instr.scalarDestRelative ? (0b1111 & ~(instr.vectorWriteMask | instr.scalarWriteMask)) : 0;
        uint32_t oneMask = instr.vectorWriteMask & instr.scalarWriteMask;

        for (size_t i = 0; i < 4; i++)
        {
        #ifdef RENUT_RECOMP
            if (i != 0 && exportRegister == "oDepth")
                break;
        #endif
            uint32_t mask = 1 << i;
            if (zeroMask & mask)
            {
                indent();
                println("{}.{} = 0.0;", exportRegister, SWIZZLES[i]);
            }
            else if (oneMask & mask)
            {
                indent();
                println("{}.{} = 1.0;", exportRegister, SWIZZLES[i]);
            }
        }

    #ifdef RENUT_RECOMP
        // Memexport: each eM# write stores its element to the stream eA addresses.
        if (exportRegister.size() == 3 && exportRegister.substr(0, 2) == "eM")
        {
            indent();
            println("memExport(eA, {}, {}, g_MemExportStream(0), g_MemExportStream(1), g_MemExportStream(2), "
                "g_MemExportStream(3));", exportRegister, exportRegister[2] - '0');
        }
    #endif
    }

    if (instr.scalarOpcode >= AluScalarOpcode::KillsEq && instr.scalarOpcode <= AluScalarOpcode::KillsOne)
    {
        shaderFlags |= SHADER_FLAG_PIXEL_KILL;  // banjo-nx (banjo_gpu_depth_only)
        indent();
        out += "clip(select(ps != 0.0, -1.0, 1.0));\n";  // banjo-nx: select(), as above
    }

    if (closeIfBracket)
    {
        --indentation;
        indent();
        out += "}\n";
    }

    if (instr.isPredicated)
    {
        --indentation;
        indent();
        out += "}\n";
    }
}
#undef DMC_KILL_OP  // dmc_devil-nx: recompile(const AluInstruction&)'s alone

#ifdef RENUT_RECOMP
// N&B constants. Most of its shaders carry no constant table, so float constants are read by
// register (g_C) over the full 256-register range of both stages, named constants become aliases
// into it, samplers cover all 32 Xenos fetch slots, and bools test the unified register file.
void ShaderRecompiler::recompileConstants(const uint8_t* shaderData)
{
    constexpr uint32_t SAMPLER_COUNT = 32;

    const auto shaderContainer = reinterpret_cast<const ShaderContainer*>(shaderData);
    const char* shaderName = isPixelShader ? "Pixel" : "Vertex";

    uint32_t constantCount = 0;
    const ConstantInfo* constantInfos = nullptr;
    if (shaderContainer->constantTableOffset != NULL)
    {
        const auto constantTableContainer = reinterpret_cast<const ConstantTableContainer*>(shaderData + shaderContainer->constantTableOffset);
        constantTableData = reinterpret_cast<const uint8_t*>(&constantTableContainer->constantTable);
        constantCount = constantTableContainer->constantTable.constants;
        constantInfos = reinterpret_cast<const ConstantInfo*>(constantTableData + constantTableContainer->constantTable.constantInfo);
    }

    for (uint32_t i = 0; i < constantCount; i++)
    {
        const ConstantInfo& constantInfo = constantInfos[i];
        const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo.name);

        switch (constantInfo.registerSet)
        {
        case RegisterSet::Float4:
            for (uint16_t j = 0; j < constantInfo.registerCount; j++)
                float4Constants.emplace(constantInfo.registerIndex + j, &constantInfo);
            break;

        case RegisterSet::Sampler:
            samplers.emplace(constantInfo.registerIndex, constantName);
            break;

        case RegisterSet::Bool:
            boolConstants.emplace(uint32_t(constantInfo.registerIndex) + (isPixelShader ? 128u : 0u), constantName);
            break;
        }
    }

    auto samplerName = [&](uint32_t index)
        {
            auto findResult = samplers.find(index);
            return findResult != samplers.end() ? std::string(findResult->second) : fmt::format("s{}", index);
        };

    out += "#ifdef __spirv__\n\n";

    println("#define g_C(INDEX) select((uint)(INDEX) < 256u, g_Ubo{}.v[min((uint)(INDEX), 255u)], 0.0)",
        shaderName);

    for (uint32_t r = 0; r < SAMPLER_COUNT; r++)
    {
        const std::string name = samplerName(r);
        for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
        {
            println("#define {}_Texture{}DescriptorIndex RENUT_SHARED_UINT({})",
                name, TEXTURE_DIMENSIONS[j], j * SAMPLER_COUNT * 4 + r * 4);
        }
        println("#define {}_SamplerDescriptorIndex RENUT_SHARED_UINT({})",
            name, std::size(TEXTURE_DIMENSIONS) * SAMPLER_COUNT * 4 + r * 4);
    }

    out += "\n#else\n\n";

    println("cbuffer {}ShaderConstants : register(b{}, space4)", shaderName, isPixelShader ? 1 : 0);
    out += "{\n";
    out += "\tfloat4 g_CArr[256] : packoffset(c0);\n";
    out += "};\n\n";
    out += "#define g_C(INDEX) select((uint)(INDEX) < 256u, g_CArr[min((uint)(INDEX), 255u)], 0.0)\n\n";

    out += "cbuffer SharedConstants : register(b2, space4)\n";
    out += "{\n";
    for (uint32_t r = 0; r < SAMPLER_COUNT; r++)
    {
        const std::string name = samplerName(r);
        for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
        {
            println("\tuint {}_Texture{}DescriptorIndex : packoffset(c{}.{});",
                name, TEXTURE_DIMENSIONS[j], j * (SAMPLER_COUNT / 4) + r / 4, SWIZZLES[r % 4]);
        }
        println("\tuint {}_SamplerDescriptorIndex : packoffset(c{}.{});",
            name, std::size(TEXTURE_DIMENSIONS) * (SAMPLER_COUNT / 4) + r / 4, SWIZZLES[r % 4]);
    }
    out += "\tDEFINE_SHARED_CONSTANTS();\n";
    out += "};\n\n";

    out += "#endif\n\n";

    for (uint32_t i = 0; i < constantCount; i++)
    {
        const ConstantInfo& constantInfo = constantInfos[i];
        const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo.name);

        if (constantInfo.registerSet == RegisterSet::Float4)
        {
            if (constantInfo.registerCount > 1)
                println("#define {}(INDEX) g_C({} + (INDEX))", constantName, constantInfo.registerIndex.get());
            else
                println("#define {} g_C({})", constantName, constantInfo.registerIndex.get());
        }
        else if (constantInfo.registerSet == RegisterSet::Bool)
        {
            println("#define {} BOOL_BIT({})", constantName, uint32_t(constantInfo.registerIndex) + (isPixelShader ? 128u : 0u));
        }
    }

    out += '\n';
}
#endif

// dmc_devil-nx (DMC-11, dmc_renut_target_wide_alpha): DMC_TARGET_WIDE_ALPHA=1 in the translator's environment defines
// it ahead of shader_common.h in every shader, whose banjoTrim then leaves the alpha of constant 927's bits 4-7 targets
// unclamped. Unset: every shader's text as before.
// Port 684 (prototype-nx, 2026-11-28; OFF): RENUT_RECOMP_PRECISE_POS=1 in the translator's environment makes the vertex
// shader's position `precise`. Games draw a Z pre-pass with one vertex shader and the colour pass with another and test
// depth EQUAL; on the Xenos the same microcode operations give the same bits in both. Without precise, DXC (and the
// drivers after it) fuse multiplies and adds into FMAs, or reorder them, differently in each shader, the last bit of the
// depth differs and the colour draw fails its test (a port: a car and a barricade drawn in the clear colour). precise
// keeps each operation that feeds oPos as written (DXIL precise, SPIR-V NoContraction, GLSL precise). Off by default: it
// changes every vertex shader's text (a new shader cache and DKSH rebuild) and can cost speed; a game with the fault
// turns it on. Unset or 0: every shader's text as before.
static bool PrecisePosition() {
    static const bool on = [] {
        const char* v = std::getenv("RENUT_RECOMP_PRECISE_POS");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}

static bool DmcTargetWideAlpha() {
    static const bool on = [] {
        const char* v = std::getenv("DMC_TARGET_WIDE_ALPHA");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}

void ShaderRecompiler::recompile(const uint8_t* shaderData, const std::string_view& include)
{
#ifdef RENUT_RECOMP
    // halo3-nx (2026-11-02): loop constants this shader defines, and those its loops use. A loop on one it does not define
    // reads the device's (g_LoopConstant): Halo 3's material shaders loop on counts the game sets per draw.
    std::set<uint32_t> definedLoops, usedLoops;
#endif
    const auto shaderContainer = reinterpret_cast<const ShaderContainer*>(shaderData);

    assert((shaderContainer->flags & 0xFFFFFF00) == 0x102A1100);
#ifndef RENUT_RECOMP
    assert(shaderContainer->constantTableOffset != NULL);
#endif

    if (DmcTargetWideAlpha())
        out += "#define DMC_TARGET_WIDE_ALPHA 1\n";  // dmc_devil-nx: shader_common.h's banjoTrim
    if (const uint32_t t = TranscendentalTruncateBits())  // port 590: shader_common.h's renutRoundMantissa
        out += fmt::format("#define RENUT_TRANSCENDENTAL_TRUNCATE_BITS {}u\n", t);
    // Port 1141: texel-addressed fetches without shader_common.h's nudge (RENUT_RECOMP_TEXEL_NUDGE=0).
    if (const char* nudge = std::getenv("RENUT_RECOMP_TEXEL_NUDGE"); nudge != nullptr && nudge[0] == '0')
        out += "#define RENUT_TEXEL_NUDGE(texCoord) (texCoord)\n";
    if (XenosMul_Mode() == XenosMulMode::kSelect)  // port 612: shader_common.h's renutXMul / renutXDot as selects
        out += "#define RENUT_XENOS_MUL_SELECT 1\n";
    out += CUBE_SLOTS_PLACEHOLDER;  // pgr3-nx: RENUT_CUBE_SLOTS or nothing, decided at the end (see there)
    out += include;
    out += '\n';

    isPixelShader = (shaderContainer->flags & 0x1) == 0;

#ifdef RENUT_RECOMP
    recompileConstants(shaderData);
#else
    const auto constantTableContainer = reinterpret_cast<const ConstantTableContainer*>(shaderData + shaderContainer->constantTableOffset);
    constantTableData = reinterpret_cast<const uint8_t*>(&constantTableContainer->constantTable);

    out += "#ifdef __spirv__\n\n";

#ifdef UNLEASHED_RECOMP
    bool isMetaInstancer = false;
    bool hasIndexCount = false;
#endif

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

#ifdef REBLUE_RECOMP
        if (isPixelShader && constantInfo->registerSet == RegisterSet::Sampler &&
            strcmp(constantName, "ShadowTexture") == 0)
        {
            hasShadowTexture = true;
        }
#endif

    #ifdef UNLEASHED_RECOMP
        if (!isPixelShader)
        {
            if (strcmp(constantName, "g_MtxProjection") == 0)
                hasMtxProjection = true;
            else if (strcmp(constantName, "g_InstanceTypes") == 0)
                isMetaInstancer = true;
            else if (strcmp(constantName, "g_IndexCount") == 0)
                hasIndexCount = true;
        }
        else
        {
            if (strcmp(constantName, "g_MtxPrevInvViewProjection") == 0)
                hasMtxPrevInvViewProjection = true;
        }
    #endif

        switch (constantInfo->registerSet)
        {
        case RegisterSet::Float4:
        {
            const char* shaderName = isPixelShader ? "Pixel" : "Vertex";

            if (constantInfo->registerCount > 1)
            {
                uint32_t tailCount = (isPixelShader ? 224 : 256) - constantInfo->registerIndex;

                println("#define {}(INDEX) select((INDEX) < {}, g_Ubo{}.v[{} + min(INDEX, {})], 0.0)",
                    constantName, tailCount, shaderName, constantInfo->registerIndex.get(), tailCount - 1);
            }
            else
            {
                println("#define {} g_Ubo{}.v[{}]",
                    constantName, shaderName, constantInfo->registerIndex.get());
            }
            
#ifdef REBLUE_RECOMP
            // BD aliases a singleton constant over an array slot; the wider registrant wins so body and cbuffer agree.
            for (uint16_t j = 0; j < constantInfo->registerCount; j++)
            {
                uint32_t reg = constantInfo->registerIndex + j;
                auto it = float4Constants.find(reg);
                if (it == float4Constants.end() || it->second->registerCount < constantInfo->registerCount)
                    float4Constants[reg] = constantInfo;
            }
#else
            for (uint16_t j = 0; j < constantInfo->registerCount; j++)
                float4Constants.emplace(constantInfo->registerIndex + j, constantInfo);
#endif

            break;
        }

        case RegisterSet::Sampler:
        {
            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            {
                println("#define {}_Texture{}DescriptorIndex RENUT_SHARED_UINT({})",
                    constantName, TEXTURE_DIMENSIONS[j], j * 64 + constantInfo->registerIndex * 4);
            }

            println("#define {}_SamplerDescriptorIndex RENUT_SHARED_UINT({})",
                constantName, std::size(TEXTURE_DIMENSIONS) * 64 + constantInfo->registerIndex * 4);

            samplers.emplace(constantInfo->registerIndex, constantName);
            break;
        }

        }
    }

#ifdef REBLUE_RECOMP
    // BD bodies reference unnamed sampler slots; emit fallback descriptor-index defines for any slot 0..15 the table didn't name.
    for (uint32_t r = 0; r < 16; r++)
    {
        if (samplers.find(r) != samplers.end())
            continue;
        for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
        {
            println("#define s{}_Texture{}DescriptorIndex RENUT_SHARED_UINT({})",
                r, TEXTURE_DIMENSIONS[j], j * 64 + r * 4);
        }
        println("#define s{}_SamplerDescriptorIndex RENUT_SHARED_UINT({})",
            r, std::size(TEXTURE_DIMENSIONS) * 64 + r * 4);
    }
#endif

    out += "\n#else\n\n";

    println("cbuffer {}ShaderConstants : register(b{}, space4)", isPixelShader ? "Pixel" : "Vertex", isPixelShader ? 1 : 0);
    out += "{\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Float4)
        {
#ifdef REBLUE_RECOMP
            // Only the alias winner gets a packoffset slot; a loser would overlap it in the cbuffer and fail DXC.
            auto winner = float4Constants.find(constantInfo->registerIndex);
            if (winner == float4Constants.end() || winner->second != constantInfo)
                continue;
#endif

            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

            print("\tfloat4 {}", constantName);

            if (constantInfo->registerCount > 1)
                print("[{}]", constantInfo->registerCount.get());

            println(" : packoffset(c{});", constantInfo->registerIndex.get());

            if (constantInfo->registerCount > 1)
            {
                uint32_t tailCount = (isPixelShader ? 224 : 256) - constantInfo->registerIndex;
                println("#define {0}(INDEX) select((INDEX) < {1}, {0}[min(INDEX, {2})], 0.0)", constantName, tailCount, tailCount - 1);
            }
        }
    }

    out += "};\n\n";

    out += "cbuffer SharedConstants : register(b2, space4)\n";
    out += "{\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Sampler)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            {
                println("\tuint {}_Texture{}DescriptorIndex : packoffset(c{}.{});",
                    constantName, TEXTURE_DIMENSIONS[j], j * 4 + constantInfo->registerIndex / 4, SWIZZLES[constantInfo->registerIndex % 4]);
            }

            println("\tuint {}_SamplerDescriptorIndex : packoffset(c{}.{});",
                constantName, 4 * std::size(TEXTURE_DIMENSIONS) + constantInfo->registerIndex / 4, SWIZZLES[constantInfo->registerIndex % 4]);
        }
    }

#ifdef REBLUE_RECOMP
    // Mirror the SPIR-V fallback: packoffset slots for any unnamed sampler index 0..15.
    for (uint32_t r = 0; r < 16; r++)
    {
        if (samplers.find(r) != samplers.end())
            continue;
        for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
        {
            println("\tuint s{}_Texture{}DescriptorIndex : packoffset(c{}.{});",
                r, TEXTURE_DIMENSIONS[j], j * 4 + r / 4, SWIZZLES[r % 4]);
        }
        println("\tuint s{}_SamplerDescriptorIndex : packoffset(c{}.{});",
            r, 4 * std::size(TEXTURE_DIMENSIONS) + r / 4, SWIZZLES[r % 4]);
    }
#endif

    out += "\tDEFINE_SHARED_CONSTANTS();\n";
    out += "};\n\n";

    out += "#endif\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Bool)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);
#ifdef REBLUE_RECOMP
            // Key named bools by the unified VS(0..127)/PS(128..255) bit so CF tests (also unified) resolve them.
            const uint32_t unifiedBit = uint32_t(constantInfo->registerIndex) + (isPixelShader ? 128u : 0u);
            println("\t#define {} BOOL_BIT({})", constantName, unifiedBit);
            boolConstants.emplace(unifiedBit, constantName);
#else
            println("\t#define {} (1 << {})", constantName, constantInfo->registerIndex + (isPixelShader ? 16 : 0));
            boolConstants.emplace(constantInfo->registerIndex, constantName);
#endif
        }
    }

    out += '\n';
#endif

    const auto shader = reinterpret_cast<const Shader*>(shaderData + shaderContainer->shaderOffset);

    out += "#ifndef __spirv__\n";

    if (isPixelShader)
        out += "[shader(\"pixel\")]\n";
    else
        out += "[shader(\"vertex\")]\n";

    out += "#endif\n";

    out += "void main(\n";

    if (isPixelShader)
    {
        out += "\tin float4 iPos : SV_Position,\n";

#ifdef RENUT_RECOMP
        // katamari-nx (2026-11-01): which inputs the GPU samples at the centroid of the covered samples under MSAA.
        // The shader's header holds the two registers the D3D runtime loads with it (both checked against the
        // emulated GPU's register log, 14 pixel shaders): fieldC is its SQ_CONTEXT_MISC (sc_sample_cntl in bits 2-3),
        // field18 its SQ_INTERPOLATOR_CNTL (sampling_pattern in the high half, 1 = the centre). The rule is Xenia's
        // GetInterpolatorSamplingPattern: sc_sample_cntl 0 every interpolator at centroids (most of Beautiful
        // Katamari's shaders), 1 every one at centres, 2 the pattern's choice per interpolator register. Without a
        // multisampled target a pixel's centroid is its centre, so this changes only MSAA draws. Before it every
        // input was at the centre: where an edge runs through pixel centres the pixel was shaded on the edge itself,
        // e.g. the line across the presents menu's big circle (its two halves meet there with the texture coordinate
        // on the border of the circle's image).
        // katamari-nx (2026-11-02): BANJO_CENTROID=0 leaves it out (every input at the centre: rc9's shaders). Checked
        // on the PC's Renut (Vulkan, the presents menu without the line) and on the console (rc10b: the presents menu
        // without the line; one first visit drew nothing, not seen again in three more). Ryujinx does not sample at
        // the centroid (its captures keep the line), so it cannot check this.
        bool centroidInput[16][16]{};
        static const bool centroidOn = [] {
            const char* value = std::getenv("BANJO_CENTROID");
            return value == nullptr || value[0] != '0';
        }();
        if (centroidOn)
        {
            const auto pixelShader = reinterpret_cast<const PixelShader*>(shader);
            const uint32_t sampleControl = (shader->fieldC >> 2) & 3;
            const uint32_t pattern = pixelShader->field18 >> 16;
            const uint32_t count = (shader->interpolatorInfo >> 5) & 0x1F;
            for (uint32_t i = 0; i < count; i++)
            {
                union
                {
                    Interpolator interpolator;
                    uint32_t value;
                };
                value = pixelShader->interpolators[i];
                const bool centroid = sampleControl == 0 || (sampleControl == 2 && !((pattern >> interpolator.reg) & 1));
                centroidInput[uint32_t(interpolator.usage) & 15][uint32_t(interpolator.usageIndex) & 15] = centroid;
            }
        }
#endif

        for (auto& [usage, usageIndex] : INTERPOLATORS)
        {
#ifdef REBLUE_RECOMP
            const char* interpolation = (usage == DeclUsage::Color) ? "centroid " : "";
#elif defined(RENUT_RECOMP)
            const char* interpolation = centroidInput[uint32_t(usage) & 15][usageIndex & 15] ? "centroid " : "";
#else
            const char* interpolation = "";
#endif
            println("\tin {3}float4 i{0}{1} : {2}{1},", USAGE_VARIABLES[uint32_t(usage)], usageIndex, USAGE_SEMANTICS[uint32_t(usage)], interpolation);
        }
#ifdef RENUT_RECOMP
        // A point sprite's coordinate across the sprite (0 to 1, from point_sprite_gs), which Xenos
        // puts in the generated register's zw.
        out += "\tin float2 iPointCoord : POINTCOORD,\n";
#endif

        out += "#ifdef __spirv__\n";
        out += "\tin bool iFace : SV_IsFrontFace\n";
        out += "#else\n";
        out += "\tin uint iFace : SV_IsFrontFace\n";
        out += "#endif\n";

        auto pixelShader = reinterpret_cast<const PixelShader*>(shader);
        pixelOutputs = pixelShader->outputs;  // banjo-nx (banjo_gpu_output_trim)
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR0)
            out += ",\n\tout float4 oC0 : SV_Target0";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR1)
            out += ",\n\tout float4 oC1 : SV_Target1";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR2)
            out += ",\n\tout float4 oC2 : SV_Target2";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR3)
            out += ",\n\tout float4 oC3 : SV_Target3";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_DEPTH)
        {
            shaderFlags |= SHADER_FLAG_PIXEL_DEPTH;  // banjo-nx (banjo_gpu_depth_only): declared, so written
            out += ",\n\tout float oDepth : SV_Depth";
        }
    }
    else
    {
        auto vertexShader = reinterpret_cast<const VertexShader*>(shader);
        for (uint32_t i = 0; i < vertexShader->vertexElementCount; i++)
        {
            union
            {
                VertexElement vertexElement;
                uint32_t value;
            };

            value = vertexShader->vertexElementsAndInterpolators[vertexShader->field18 + i];

        #ifdef RENUT_RECOMP
            // N&B refetches the same element from several instructions (one per branch);
            // declare the input once and map every fetch address to it.
            bool alreadyDeclared = false;
            for (auto& [address, declared] : vertexElements)
            {
                if (declared.usage == vertexElement.usage && declared.usageIndex == vertexElement.usageIndex)
                    alreadyDeclared = true;
            }
            if (alreadyDeclared)
            {
                vertexElements.emplace(uint32_t(vertexElement.address), vertexElement);
                continue;
            }
        #endif

            const char* usageType = USAGE_TYPES[uint32_t(vertexElement.usage)];

        #ifdef UNLEASHED_RECOMP
            if ((vertexElement.usage == DeclUsage::TexCoord && vertexElement.usageIndex == 2 && isMetaInstancer) ||
                (vertexElement.usage == DeclUsage::Position && vertexElement.usageIndex == 1))
            {
                usageType = "uint4";
            }
        #endif

            out += '\t';

            bool locatedInput = false;
            for (auto& usageLocation : USAGE_LOCATIONS)
            {
                if (usageLocation.usage == vertexElement.usage && usageLocation.usageIndex == vertexElement.usageIndex)
                {
                    print("[[vk::location({})]] ", usageLocation.location);
                    locatedInput = true;
                    break;
                }
            }
            assert(locatedInput);
            // Port 609 (kanelynch-nx, 2026-12-04): which element has no row (the assert is gone in a release build, and
            // DXC only says "partial explicit stage input location assignment").
            if (!locatedInput)
                fprintf(stderr, "renut_vertex_input_without_location: %s%u\n",
                    USAGE_SEMANTICS[uint32_t(vertexElement.usage)], uint32_t(vertexElement.usageIndex));

            println("in {0} i{1}{2} : {3}{2},", usageType, USAGE_VARIABLES[uint32_t(vertexElement.usage)],
                uint32_t(vertexElement.usageIndex), USAGE_SEMANTICS[uint32_t(vertexElement.usage)]);

            vertexElements.emplace(uint32_t(vertexElement.address), vertexElement);
        }

    #ifdef UNLEASHED_RECOMP
        if (hasIndexCount)
        {
            out += "\tin uint iVertexId : SV_VertexID,\n";
            out += "\tin uint iInstanceId : SV_InstanceID,\n";
        }
    #elif defined(RENUT_RECOMP)
        // Xenos loads the vertex index into r0.x; vfetches without a vertex element index with it.
        // The instance ID is the patch of a tessellated draw (see renutVertexRegisters).
        out += "\tin uint iVertexId : SV_VertexID,\n";
        out += "\tin uint iInstanceId : SV_InstanceID,\n";
    #endif

        out += PrecisePosition() ? "\tout precise float4 oPos : SV_Position" : "\tout float4 oPos : SV_Position";  // port 684

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            print(",\n\tout float4 o{0}{1} : {2}{1}", USAGE_VARIABLES[uint32_t(usage)], usageIndex, USAGE_SEMANTICS[uint32_t(usage)]);
    #ifdef RENUT_RECOMP
        // Point sprites (point_sprite_gs on the host): the sprite coordinate the pixel shader finds
        // in its generated register (0 for other primitives), and the point size.
        out += ",\n\tout float2 oPointCoord : POINTCOORD,\n\tout float oPointSize : POINTSIZE";
        // Replaced by the kill output once the body shows whether the shader writes oPts.z. Last,
        // after the interpolators: before them it would move each one a register away from where
        // the pixel shader reads it, and D3D12 refuses to link the pair.
        out += KILL_OUTPUT_PLACEHOLDER;
    #endif
    }

    out += ")\n";
    out += "{\n";

#ifdef UNLEASHED_RECOMP
    if (hasMtxProjection)
    {
        specConstantsMask |= SPEC_CONSTANT_REVERSE_Z;

        out += "\toPos = 0.0;\n";

        out += "\tfloat4x4 mtxProjection = float4x4(g_MtxProjection(0), g_MtxProjection(1), g_MtxProjection(2), g_MtxProjection(3));\n";
        out += "\tfloat4x4 mtxProjectionReverseZ = mul(mtxProjection, float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 1, 1));\n";

        out += "\t[unroll] for (int iterationIndex = 0; iterationIndex < 2; iterationIndex++)\n";
        out += "\t{\n";
    }
#endif

    if (shaderContainer->definitionTableOffset != NULL)
    {
        auto definitionTable = reinterpret_cast<const DefinitionTable*>(shaderData + shaderContainer->definitionTableOffset);
        auto definitions = definitionTable->definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Float4Definition*>(definitions);
            auto value = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + definition->physicalOffset);
            for (uint16_t i = 0; i < (definition->count + 3) / 4; i++)
            {
#ifdef REBLUE_RECOMP
                // BD bakes the sun-shadow receiver PCF tap offsets as shader
                // literals in 1/1024-of-the-map UV units, folded into 0.5+k
                // and 1.0+k anchors plus the raw 1/1024 frac-stagger stride.
                // Their world footprint scales with the shadow coverage box
                // (bd_shadow_distance), so re-anchor each such component on
                // g_ShadowPcfScale (SharedConstants c20.z, byte 328, =
                // max(1/distance, 1024/dimension)). Bit-exact identity at
                // scale 1.0. Gated to pixel shaders sampling ShadowTexture;
                // the +/-3/1024 window (anchors excluded) matches exactly the
                // kernel literals across every BD receiver and nothing else.
                auto shadowKernelComponent = [&](uint32_t u) -> std::string
                {
                    if (hasShadowTexture)
                    {
                        if (u == 0x3A800000)
                            return fmt::format("(asfloat(0x{:X}u) * g_ShadowPcfScale)", u);
                        float f;
                        memcpy(&f, &u, sizeof(f));
                        for (float anchor : { 0.5f, 1.0f })
                        {
                            float d = f > anchor ? f - anchor : anchor - f;
                            if (f != anchor && d <= 3.0f / 1024.0f)
                                return fmt::format("({} + (asfloat(0x{:X}u) - {}) * g_ShadowPcfScale)", anchor, u, anchor);
                        }
                    }
                    return fmt::format("asfloat(0x{:X}u)", u);
                };
                println("\tfloat4 c{} = float4({}, {}, {}, {});",
                    definition->registerIndex + i - (isPixelShader ? 256 : 0),
                    shadowKernelComponent(value[0].get()), shadowKernelComponent(value[1].get()),
                    shadowKernelComponent(value[2].get()), shadowKernelComponent(value[3].get()));
#elif defined(RENUT_RECOMP)
                {
                    // banjo-nx (banjo_gpu_literals_cbuf, package 27, from banjo-nx's translator): a component NAK cannot
                    // encode as an immediate (any of the low 12 mantissa bits set: the shadow taps' offsets and the
                    // like) is read from the shader's own constant register instead, a free constant-bank operand,
                    // where NAK moves a 32-bit immediate into a register before each use. The renderer writes the
                    // shader's literal values into those registers of every draw's constants (UploadFloatConstants),
                    // as the console's Direct3D loads them at SetShader, so the value read is the literal. Off with
                    // BANJO_RENUT_LITERALS_CBUF=0 in the build's environment.
                    static const bool literalsCbuf = [] {
                        const char *off = std::getenv("BANJO_RENUT_LITERALS_CBUF");
                        return !(off && off[0] == '0');
                    }();
                    const uint32_t reg = definition->registerIndex + i - (isPixelShader ? 256 : 0);
                    const uint32_t words[4] = { value[0].get(), value[1].get(), value[2].get(), value[3].get() };
                    if (reg < 256)
                        allLiterals.push_back({ reg, words[0], words[1], words[2], words[3] });
                    std::string comps[4];
                    bool fromBuffer = false;
                    for (uint32_t k = 0; k < 4; ++k)
                    {
                        if (literalsCbuf && (words[k] & 0xFFFu) != 0 && reg < 256)
                        {
                            comps[k] = fmt::format("g_C({}).{}", reg, "xyzw"[k]);
                            fromBuffer = true;
                        }
                        else
                        {
                            comps[k] = fmt::format("asfloat(0x{:X}u)", words[k]);
                        }
                    }
                    if (fromBuffer)
                    {
                        println("\tfloat4 c{} = float4({}, {}, {}, {});", reg, comps[0], comps[1], comps[2], comps[3]);
                        cbufLiterals.push_back({ reg, words[0], words[1], words[2], words[3] });
                    }
                    else
                    {
                        println("\tfloat4 c{} = asfloat(uint4(0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}));", reg, words[0], words[1], words[2], words[3]);
                    }
                }
#else
                println("\tfloat4 c{} = asfloat(uint4(0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}));",
                    definition->registerIndex + i - (isPixelShader ? 256 : 0), value[0].get(), value[1].get(), value[2].get(), value[3].get());
#endif
#ifdef RENUT_RECOMP
                literalConstants.insert(definition->registerIndex + i - (isPixelShader ? 256 : 0));
#ifdef RENUT_XENOS_XMUL
                for (uint32_t k = 0; k < 4; ++k)
                    productLiterals[fmt::format("c{}.{}", definition->registerIndex + i - (isPixelShader ? 256 : 0),
                                                SWIZZLES[k])] = value[k].get();
#endif
#endif

                value += 4;
            }
            definitions += 2;
        }
        ++definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Int4Definition*>(definitions);
            for (uint16_t i = 0; i < definition->count; i++)
            {
                union
                {
                    uint32_t value;
                    struct
                    {
                        int8_t x;
                        int8_t y;
                        int8_t z;
                        int8_t w;
                    };
                };

                value = definition->values[i].get();

                const bool unsignedCountStart = LoopCountUnsigned();  // port 915
                println("\tint4 i{} = int4({}, {}, {}, {});",
                    (definition->registerIndex - 8992) / 4 + i, unsignedCountStart ? int(uint8_t(x)) : int(x),
                    unsignedCountStart ? int(uint8_t(y)) : int(y), int(z), int(w));
#ifdef RENUT_RECOMP
                definedLoops.insert((definition->registerIndex - 8992) / 4 + i);
#endif
            }
#ifdef RENUT_RECOMP
            // One (register, count) header word followed by the values.
            definitions += 1;
#else
            definitions += 2;
#endif
            definitions += definition->count;
        }

        out += "\n";
    }

#ifdef RENUT_RECOMP
    out += LOOP_CONSTANTS_PLACEHOLDER;  // halo3-nx
#endif

    bool printedRegisters[32]{};

    uint32_t interpolatorCount = (shader->interpolatorInfo >> 5) & 0x1F;

    for (uint32_t i = 0; i < interpolatorCount; i++)
    {
        union
        {
            Interpolator interpolator;
            uint32_t value;
        };
    
        if (isPixelShader)
        {
            value = reinterpret_cast<const PixelShader*>(shader)->interpolators[i];
#ifdef RENUT_RECOMP
            // Port 1108 (gracemeria-nx, 2026-12-26): two of Ace Combat 6's pixel shaders read a DEPTH0 interpolator. No
            // vertex shader writes one and INTERPOLATORS has none, so the shader did not compile (iDepth0 undeclared, and
            // its draws were lost): the register starts at zero. Any other usage missing there still fails, on purpose: it
            // is a switch of renut_interpolators.h to turn on.
            if (interpolator.usage == DeclUsage::Depth)
            {
                fmt::println(stderr, "pixel shader input DEPTH{} (r{}) reads zero", uint32_t(interpolator.usageIndex),
                             uint32_t(interpolator.reg));
                println("\tfloat4 r{} = 0.0;", uint32_t(interpolator.reg));
            }
            else
#endif
            println("\tfloat4 r{} = i{}{};", uint32_t(interpolator.reg), USAGE_VARIABLES[uint32_t(interpolator.usage)], uint32_t(interpolator.usageIndex));
            printedRegisters[interpolator.reg] = true;
        }
        else
        {
            auto vertexShader = reinterpret_cast<const VertexShader*>(shader);
            value = vertexShader->vertexElementsAndInterpolators[vertexShader->field18 + vertexShader->vertexElementCount + i];
        #ifdef RENUT_RECOMP
            // Exports address interpolators by register, not by position in this list.
            interpolators.emplace(uint32_t(interpolator.reg), fmt::format("o{}{}", USAGE_VARIABLES[uint32_t(interpolator.usage)], uint32_t(interpolator.usageIndex)));
        #else
            interpolators.emplace(i, fmt::format("o{}{}", USAGE_VARIABLES[uint32_t(interpolator.usage)], uint32_t(interpolator.usageIndex)));
        #endif
        }
    }

    if (!isPixelShader)
    {
    #if defined(UNLEASHED_RECOMP)
        if (!hasMtxProjection)
            out += "\toPos = 0.0;\n";
    #elif defined(REBLUE_RECOMP)
        // Always define SV_Position so a skipped position-write block doesn't leave it undef.
        out += "\toPos = 0.0;\n";
    #endif

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            println("\to{}{} = 0.0;", USAGE_VARIABLES[uint32_t(usage)], usageIndex);
    #ifdef RENUT_RECOMP
        out += "\toPointCoord = 0.0;\n";
        out += "\toPointSize = 0.0;\n";
    #endif

        out += "\n";
    }

    for (size_t i = 0; i < 32; i++)
    {
        if (!printedRegisters[i])
        {
            print("\tfloat4 r{} = ", i);
        #ifdef RENUT_RECOMP
            // Pixel parameters are enabled when the low byte has bit 1 (the pixel position: one
            // N&B shader has only that) or bit 2 (the point sprite coordinate: N&B's rotated
            // sparkles have only that); usually both, 6. With neither the register byte is
            // meaningless (0). With bit 2 alone it can also be 0 when r0 is an interpolator,
            // which the printed check above skips.
            // kameo-nx (2026-11-04): Kameo's sprites (dust motes, water cannon spray) have neither bit with the register
            // byte set, 1 or 2, the first register after their interpolators: 4 of its 4,490 pixel shaders, none of which
            // writes that register first. They read its zw, which was left at zero: one fixed texel.
            if (isPixelShader && ((shader->fieldC & 0x6) != 0 || ((shader->fieldC >> 8) & 0xFF) != 0) &&
                i == ((shader->fieldC >> 8) & 0xFF))
            {
                // xy the pixel position (x negated on back faces), zw the point sprite coordinate.
                // The position is in guest pixels: the host targets are g_ResolutionScale times
                // the guest's size, so a host pixel is a fraction of one. While tiling it is
                // relative to the draw's tile (g_PixelOrigin), as the EDRAM position is
                // (Renut upstream 574b488, the Jinjo Bingo silhouette; banjo-nx 2026-10-19).
                out += "float4((iPos.xy / g_ResolutionScale - 0.5 - g_PixelOrigin) * float2(iFace ? 1.0 : -1.0, 1.0), iPointCoord);\n";
            }
        #else
            if (isPixelShader && i == ((shader->fieldC >> 8) & 0xFF))
            {
                out += "float4((iPos.xy - 0.5) * float2(iFace ? 1.0 : -1.0, 1.0), 0.0, 0.0);\n";
            }
        #endif
        #ifdef UNLEASHED_RECOMP
            else if (!isPixelShader && hasIndexCount && i == 0)
            {
                out += "float4(iVertexId + g_IndexCount.x * iInstanceId, 0.0, 0.0, 0.0);\n";
            }
        #endif
            else
            {
                out += "0.0;\n";
            }
        }
    }

#ifdef RENUT_RECOMP
    // Xenos starts a vertex shader with the vertex index (or a tessellated vertex's patch and
    // domain location) in r0 and r1.
    if (!isPixelShader)
    {
        out += "\trenutVertexRegisters(iVertexId, iInstanceId, g_Tessellation, r0, r1);\n";
        out += CONTROL_POINTS_PLACEHOLDER;
    }
#endif

    out += "\tint a0 = 0;\n";
    out += "\tint aL = 0;\n";
    out += "\tbool p0 = false;\n";
    out += "\tfloat ps = 0.0;\n";
#ifdef RENUT_RECOMP
    out += "\tfloat lod = 0.0;\n";
    if (RegGradientsOn())
        out += REG_GRADIENTS_PLACEHOLDER;  // port 916: gradH and gradV, when the shader uses them
    out += FETCH_INDEX_PLACEHOLDER;  // port 1201: renutFetchIndex, when the shader keeps an index
    if (!isPixelShader)
    {
        // Export targets with no host output: point size and memexport address/data.
        out += "\tfloat4 oPts = 0.0;\n";
        out += "\tfloat4 oUnused = 0.0;\n";  // dishonored-nx: exports to an unlisted interpolator
        out += "\tfloat4 eA = 0.0;\n";
        out += "\tfloat4 eM0 = 0.0;\n";
        out += "\tfloat4 eM1 = 0.0;\n";
        out += "\tfloat4 eM2 = 0.0;\n";
        out += "\tfloat4 eM3 = 0.0;\n";
        out += "\tfloat4 eM4 = 0.0;\n";
    }
#endif
    if (isPixelShader)
    {
#ifdef UNLEASHED_RECOMP
        out += "\tfloat2 pixelCoord = 0.0;\n";
#endif
        out += "\tCubeMapData cubeMapData = (CubeMapData)0;\n";
#ifdef REBLUE_RECOMP
        if (hasShadowTexture)
            out += "\tfloat2 shadowTapUV[8] = (float2[8])0;\n";
#endif
    }

    const be<uint32_t>* code = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + shader->physicalOffset);

    union
    {
        ControlFlowInstruction controlFlow[2];
        struct
        {
            uint32_t code0;
            uint32_t code1;
            uint32_t code2;
            uint32_t code3;
        };
    };

    auto controlFlowCode = code;
    uint32_t instrAddress = 0;
    uint32_t instrSize = shader->size;
    bool simpleControlFlow = true;

    // renut-ultimate (port 475): the straight-line order of an acyclic shader the structurizer rejects (see there).
    bool reordered = false;
    std::vector<uint32_t> reorderPosition;    // CF instruction -> its position
    std::vector<uint8_t> reorderFallsThrough; // CF instruction -> goes on to the next one
    std::vector<size_t> reorderBlockStart;    // where each CF instruction's text starts in `out`
    std::vector<std::vector<uint32_t>> reorderNext;  // pgr3-nx: CF instruction -> its successors (the reorder's graph)

#ifdef RENUT_RECOMP
    // Per-instruction control flow summary for the structurizer below.
    // ssasr-nx (2026-11-25): BackCond, a conditional jump to an earlier instruction (a do-while's back edge).
    enum class CfKind : uint8_t { None, Cond, Uncond, LoopStart, LoopEnd, BackCond };
    struct CfSummary
    {
        CfKind kind = CfKind::None;
        uint32_t target = 0;
    };
    std::vector<CfSummary> cfSummaries;
    // fable2-nx (2026-11-15): each conditional jump's test (predicate or bool constant, and its sense), and the jumps
    // whose test is known true where they stand (see below).
    struct CfJumpTest
    {
        bool predicated = false;
        uint32_t boolAddress = 0;
        uint32_t condition = 0;
    };
    std::unordered_map<uint32_t, CfJumpTest> cfJumpTests;
    std::set<uint32_t> knownTakenJumps;
    std::vector<uint32_t> knownTakenCandidates;  // fable2-nx (2026-11-16): applied only when the structurizer needs them
    // Port 1180 (mf2_nx, MasaGratoR, 2026-12-26): the conditional jumps that change nothing (see the structurizer's tries).
    std::set<uint32_t> noopJumps;
    std::set<uint32_t> cfWritesPredicate;  // exec blocks with an ALU instruction that writes p0 (SETP*)
    std::vector<uint32_t> loopStarts;
    std::unordered_map<uint32_t, uint32_t> loopEndFor;
    // ssasr-nx (2026-11-25): a do-while's head (the back edge's target) -> its back edge.
    std::unordered_map<uint32_t, uint32_t> doWhileEndFor;
    std::vector<ControlFlowInstruction> cfs;

    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : controlFlow)
        {
            uint32_t address = 0;

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                break;

            default:
                break;
            }

            if (address != 0)
                instrSize = std::min<uint32_t>(instrSize, address * 12);

            cfs.push_back(cfInstr);
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }

    const uint32_t instrCount = (instrSize / 12) * 2;
    if (cfs.size() > instrCount)
        cfs.resize(instrCount);

    if (SpliceOutlinedOn())
        SpliceOutlinedBranches(cfs);

    // renut-ultimate (port 409): the summaries, jump tests and predicate writers in the spliced order.
    const uint32_t cfCount = std::min<uint32_t>(instrCount, uint32_t(cfs.size()));
    for (uint32_t cfIndex = 0; cfIndex < cfCount; ++cfIndex)
    {
        const auto& cfInstr = cfs[cfIndex];

        switch (cfInstr.opcode)
        {
        case ControlFlowOpcode::LoopStart:
            loopStarts.push_back(cfIndex);
            cfSummaries.push_back({ CfKind::LoopStart, 0 });
            break;

        case ControlFlowOpcode::LoopEnd:
            if (loopStarts.empty())
                simpleControlFlow = false;
            else
            {
                loopEndFor[loopStarts.back()] = cfIndex;
                loopStarts.pop_back();
            }
            cfSummaries.push_back({ CfKind::LoopEnd, 0 });
            break;

        case ControlFlowOpcode::CondJmp:
        {
            // ssasr-nx (2026-11-25): a conditional jump back to an earlier instruction closes a do-while loop
            // [target, this jump] (the compiler's lowering of a loop the Xenos loop instructions do not
            // carry). Sonic & SEGA All-Stars Racing has 12 pixel shaders with two such loops each; as switch(pc)
            // state machines their SPIR-V copies thousands of phi values per iteration and uam (deko3d) did not
            // finish compiling them in 30 minutes (5-13 GB each). One back edge per head; anything else still
            // falls back to the state machine.
            if (DoWhileOn() && !cfInstr.condJmp.isUnconditional && cfInstr.condJmp.address <= cfIndex)
            {
                const uint32_t head = uint32_t(cfInstr.condJmp.address);
                if (doWhileEndFor.count(head) != 0)
                    simpleControlFlow = false;
                else
                    doWhileEndFor[head] = cfIndex;
                cfSummaries.push_back({ CfKind::BackCond, head });
                break;
            }
            if (cfInstr.condJmp.direction || cfInstr.condJmp.address <= cfIndex)
                simpleControlFlow = false;

            cfSummaries.push_back({
                cfInstr.condJmp.isUnconditional ? CfKind::Uncond : CfKind::Cond,
                uint32_t(cfInstr.condJmp.address) });
            if (!cfInstr.condJmp.isUnconditional)
                cfJumpTests[cfIndex] = { bool(cfInstr.condJmp.isPredicated), uint32_t(cfInstr.condJmp.boolAddress),
                                         uint32_t(cfInstr.condJmp.condition) };
            break;
        }

        default:
            break;
        }

        if (cfSummaries.size() == cfIndex)
            cfSummaries.push_back({});

        // fable2-nx (port 397): an exec block; does it write the predicate?
        uint32_t execAddress = 0;
        switch (cfInstr.opcode)
        {
        case ControlFlowOpcode::Exec:
        case ControlFlowOpcode::ExecEnd:
            execAddress = cfInstr.exec.address;
            break;
        case ControlFlowOpcode::CondExec:
        case ControlFlowOpcode::CondExecEnd:
        case ControlFlowOpcode::CondExecPredClean:
        case ControlFlowOpcode::CondExecPredCleanEnd:
            execAddress = cfInstr.condExec.address;
            break;
        case ControlFlowOpcode::CondExecPred:
        case ControlFlowOpcode::CondExecPredEnd:
            execAddress = cfInstr.condExecPred.address;
            break;
        default:
            break;
        }
        if (execAddress != 0)
        {
            const uint32_t execCount = cfInstr.exec.count, execSequence = cfInstr.exec.sequence;
            for (uint32_t n = 0; n < execCount; ++n)
            {
                if ((execSequence >> (2 * n)) & 1)
                    continue;  // a fetch
                // Port 1139 (dmc4-nx's guard, through clos2-nx): only inside the microcode. A damaged dump named addresses past
                // the buffer and the translator crashed at a random shader; no good shader gets here.
                if ((execAddress + n + 1) * 12 > shader->size)
                    break;
                const be<uint32_t>* alu = code + (execAddress + n) * 3;
                const uint32_t scalarOp = uint32_t(alu[0]) >> 26, vectorOp = (uint32_t(alu[2]) >> 24) & 31;
                if ((scalarOp >= uint32_t(AluScalarOpcode::SetpEq) && scalarOp <= uint32_t(AluScalarOpcode::SetpRstr)) ||
                    (vectorOp >= uint32_t(AluVectorOpcode::SetpEqPush) && vectorOp <= uint32_t(AluVectorOpcode::SetpGePush)))
                {
                    cfWritesPredicate.insert(cfIndex);
                    break;
                }
            }
        }
    }

    if (!loopStarts.empty())
        simpleControlFlow = false;

    // fable2-nx (2026-11-15, Fable 2's 1 MB shaders): "i: cjmp !p0, j+1; [exec blocks]; j: cjmp p0, B": jump j is reached
    // only through i's fall-through (no other jump lands in i+1..j), where p0 is known set unless an exec block between
    // them writes it (SETP*), so j is an unconditional jump: the Xbox 360 compiler's form of "if (!p0) { .. }" when the
    // then-block ends where the else would. The structurizer took j for a conditional jump out of its region and sent the
    // whole shader to the switch(pc) state machine: 9 of Fable's 130 shaders, among them the terrain pixel shader
    // 189401DA (26 control flow instructions, 44499 Maxwell instructions, 255 registers, 52 KB of scratch) and the
    // 1.1 MB vertex shader C6F41EDC. The same for a bool constant tested with opposite senses (nothing writes those).
    {
        std::unordered_map<uint32_t, std::vector<uint32_t>> jumpsInto;
        for (uint32_t k = 0; k < cfSummaries.size(); ++k)
            if (cfSummaries[k].kind == CfKind::Cond || cfSummaries[k].kind == CfKind::Uncond)
                jumpsInto[cfSummaries[k].target].push_back(k);
        for (uint32_t j = 1; j < cfSummaries.size(); ++j)
        {
            const auto b = cfJumpTests.find(j);
            if (cfSummaries[j].kind != CfKind::Cond || b == cfJumpTests.end())
                continue;
            int64_t i = int64_t(j) - 1;
            bool clean = true;
            while (i >= 0 && cfSummaries[size_t(i)].kind == CfKind::None)
            {
                if (b->second.predicated && cfWritesPredicate.count(uint32_t(i)))
                {
                    clean = false;
                    break;
                }
                --i;
            }
            if (!clean || i < 0)
                continue;
            const auto a = cfJumpTests.find(uint32_t(i));
            if (cfSummaries[size_t(i)].kind != CfKind::Cond || a == cfJumpTests.end() || cfSummaries[size_t(i)].target != j + 1)
                continue;
            const bool sameTest = a->second.predicated == b->second.predicated &&
                                  (a->second.predicated || a->second.boolAddress == b->second.boolAddress);
            if (!sameTest || a->second.condition == b->second.condition)
                continue;
            bool onlyFallThrough = true;
            for (uint32_t t = uint32_t(i) + 1; t <= j && onlyFallThrough; ++t)
            {
                const auto in = jumpsInto.find(t);
                if (in != jumpsInto.end())
                    for (uint32_t from : in->second)
                        if (from != uint32_t(i))
                            onlyFallThrough = false;
            }
            if (!onlyFallThrough)
                continue;
            // fable2-nx (2026-11-16): only a candidate. The rule is applied only to a shader the structurizer rejects
            // without it (below): with it on every shader, the title screen stuttered and the idle demo froze, while
            // the shaders it is for (the 9 giants) were all state-machine ones.
            knownTakenCandidates.push_back(j);
        }
    }

    if (simpleControlFlow)
    {
        // Recursive-descent structurizer. Xenos control flow in practice is
        // structured code lowered to forward jumps: "cjmp c, ELSE; then;
        // jmp MERGE; ELSE: else" diamonds where the compiler may retarget the
        // then-exit jump at an ENCLOSING merge point (jump chaining), plus
        // LoopStart/LoopEnd pairs. structure walks a region [lo, hi) with
        // the continuation index "cont" (where control flows after hi): a
        // trailing unconditional jump to the continuation is a no-op after
        // structuring, a conditional jump opens an if (with an else branch
        // when the instruction before its target is an unconditional jump to
        // a legal merge point). Any other shape rejects the shader back to
        // the switch(pc) state machine.
        const uint32_t instrCount = (instrSize / 12) * 2;
        if (cfSummaries.size() > instrCount)
            cfSummaries.resize(instrCount);

        // ssasr-nx (2026-11-25): do-while heads whose body is being structured (the recursion meets the head again).
        std::unordered_set<uint32_t> doWhileOpen;
        std::function<bool(uint32_t, uint32_t, uint32_t)> structure =
            [&](uint32_t lo, uint32_t hi, uint32_t cont) -> bool
        {
            uint32_t i = lo;
            while (i < hi)
            {
                // ssasr-nx (2026-11-25): a do-while [i, e]: its body [i, e) is a region whose continuation is the back
                // edge e (a jump to e is the loop's "continue"; one past it would leave the loop: rejected), and the
                // whole loop must lie inside this region.
                auto doWhile = doWhileEndFor.find(i);
                if (doWhile != doWhileEndFor.end() && doWhileOpen.count(i) == 0)
                {
                    const uint32_t e = doWhile->second;
                    if (e >= hi)
                        return false;
                    doWhileOpen.insert(i);
                    doLabels.insert(i);
                    doWhileEnds.insert(e);
                    if (!structure(i, e, e))
                        return false;
                    i = e + 1;
                    continue;
                }
                const CfSummary& summary = cfSummaries[i];
                switch (summary.kind)
                {
                case CfKind::Uncond:
                {
                    if (i + 1 == hi && (summary.target == cont || summary.target == hi))
                        i = hi;
                    else
                        return false;
                    break;
                }
                case CfKind::Cond:
                {
                    const uint32_t t = summary.target;
                    if (t > hi)
                    {
                        if (t != cont)
                            return false;
                        ++ifEndLabels[hi];
                        if (!structure(i + 1, hi, cont))
                            return false;
                        i = hi;
                    }
                    // A then-exit jump targeting the cond target itself is a
                    // no-op (empty else); fall through to the plain-if path,
                    // whose trailing-jump rule deletes it.
                    else if (t < hi && t - 1 > i && cfSummaries[t - 1].kind == CfKind::Uncond &&
                             cfSummaries[t - 1].target != t)
                    {
                        const uint32_t merge = cfSummaries[t - 1].target;
                        if (merge == cont || merge == hi)
                        {
                            elseLabels.insert(t);
                            ++ifEndLabels[hi];
                            if (!structure(i + 1, t - 1, merge == cont ? cont : hi))
                                return false;
                            if (!structure(t, hi, cont))
                                return false;
                            i = hi;
                        }
                        else if (merge < hi)
                        {
                            elseLabels.insert(t);
                            ++ifEndLabels[merge];
                            if (!structure(i + 1, t - 1, merge))
                                return false;
                            if (!structure(t, merge, merge))
                                return false;
                            i = merge;
                        }
                        else
                        {
                            return false;
                        }
                    }
                    else
                    {
                        ++ifEndLabels[t];
                        if (!structure(i + 1, t, t == hi ? cont : t))
                            return false;
                        i = t;
                    }
                    break;
                }
                case CfKind::LoopStart:
                {
                    auto loopEnd = loopEndFor.find(i);
                    if (loopEnd == loopEndFor.end() || loopEnd->second >= hi)
                        return false;
                    if (!structure(i + 1, loopEnd->second, loopEnd->second))
                        return false;
                    i = loopEnd->second + 1;
                    break;
                }
                case CfKind::LoopEnd:
                    return false; // reached without its LoopStart

                case CfKind::BackCond:
                    return false; // ssasr-nx: a back edge reached outside its do-while (misnested)

                default:
                    ++i;
                    break;
                }
            }
            return true;
        };

        simpleControlFlow = structure(0, instrCount, instrCount);
    #ifdef RENUT_RECOMP
        // Port 1180 (mf2_nx, MasaGratoR, 2026-12-14 there): "cjmp p0==c, T" over exec blocks that each run only when p0 != c changes
        // nothing: taken, none of the blocks it skips would run (so none writes p0 either); not taken, the same blocks run
        // as after it. The Xbox 360 compiler ends an if with one over its else blocks (Mafia II's SSAO, 18DE6481), T outside
        // the region, and the whole shader went to the switch(pc) state machine (63 registers). Such a jump is taken out.
        // Only for a shader rejected as it stands, as the known-taken jumps below: no other shader's text changes.
        // RENUT_RECOMP_NOOP_JUMPS=0 in the build's environment leaves this out.
        static const bool noopJumpsOn = [] {
            const char *v = std::getenv("RENUT_RECOMP_NOOP_JUMPS");
            return !(v && v[0] == '0');
        }();
        const auto structureAgain = [&] {  // (nothing left over from the try before)
            ifEndLabels.clear();
            elseLabels.clear();
            doLabels.clear();
            doWhileEnds.clear();
            doWhileOpen.clear();
            return structure(0, instrCount, instrCount);
        };
        if (noopJumpsOn && !simpleControlFlow)
        {
            const uint32_t count = std::min<uint32_t>(uint32_t(cfSummaries.size()), uint32_t(cfs.size()));
            for (const auto& [j, test] : cfJumpTests)
            {
                if (j >= count || !test.predicated || cfSummaries[j].kind != CfKind::Cond || cfSummaries[j].target <= j + 1 ||
                    cfSummaries[j].target > count)
                    continue;
                bool noop = true;
                for (uint32_t k = j + 1; k < cfSummaries[j].target && noop; ++k)
                    noop = cfs[k].opcode == ControlFlowOpcode::CondExecPred &&  // (not one that ends the shader)
                           uint32_t(cfs[k].condExecPred.condition) != test.condition;
                if (noop)
                    noopJumps.insert(j);
            }
            for (const uint32_t j : noopJumps)
                cfSummaries[j].kind = CfKind::None;
            if (!noopJumps.empty())
                simpleControlFlow = structureAgain();
        }
        // fable2-nx (2026-11-16): a shader rejected as it stands gets its known-taken jumps (above) and a second try.
        // renut-ultimate (port 397): RENUT_RECOMP_KNOWN_TAKEN=0 in the build's environment leaves them out.
        static const bool knownTakenOn = [] {
            const char *v = std::getenv("RENUT_RECOMP_KNOWN_TAKEN");
            return !(v && v[0] == '0');
        }();
        if (knownTakenOn && !simpleControlFlow && !knownTakenCandidates.empty())
        {
            for (const uint32_t j : knownTakenCandidates)
            {
                if (j < cfSummaries.size() && noopJumps.count(j) == 0)
                {
                    cfSummaries[j].kind = CfKind::Uncond;
                    knownTakenJumps.insert(j);
                }
            }
            simpleControlFlow = structureAgain();
            if (!simpleControlFlow)
                knownTakenJumps.clear();
        }
        if (!simpleControlFlow)
            noopJumps.clear();
    #endif
    }

    if (!simpleControlFlow)
    {
        ifEndLabels.clear();
        elseLabels.clear();
        doLabels.clear();
        doWhileEnds.clear();
        // renut-ultimate (port 475, 2026-12-01): which shaders the state machine gets, and whether shaders/XenosRecomp's
        // straight-line reorder (acyclic control flow with jumps back) could have taken them: their CF instructions,
        // loops or calls, and an acyclic graph (Kahn over the fall-throughs and jump targets, as there).
        {
            const uint32_t n = std::min<uint32_t>(instrCount, uint32_t(cfs.size()));
            bool loopsOrCalls = false;
            std::vector<std::vector<uint32_t>> next(n);
            std::vector<uint32_t> incoming(n, 0);
            for (uint32_t k = 0; k < n; ++k)
            {
                const auto op = cfs[k].opcode;
                if (op == ControlFlowOpcode::LoopStart || op == ControlFlowOpcode::LoopEnd ||
                    op == ControlFlowOpcode::CondCall || op == ControlFlowOpcode::Return)
                    loopsOrCalls = true;
                const bool falls = op != ControlFlowOpcode::ExecEnd &&
                                   !(op == ControlFlowOpcode::CondJmp && cfs[k].condJmp.isUnconditional);
                if (falls && k + 1 < n)
                    next[k].push_back(k + 1);
                if (op == ControlFlowOpcode::CondJmp && uint32_t(cfs[k].condJmp.address) < n &&
                    uint32_t(cfs[k].condJmp.address) != k + 1)
                    next[k].push_back(uint32_t(cfs[k].condJmp.address));
                for (uint32_t s : next[k])
                    ++incoming[s];
            }
            std::vector<uint32_t> ready;
            for (uint32_t k = 0; k < n; ++k)
                if (incoming[k] == 0)
                    ready.push_back(k);
            uint32_t placed = 0;
            while (!ready.empty())
            {
                const uint32_t k = ready.back();
                ready.pop_back();
                ++placed;
                for (uint32_t s : next[k])
                    if (--incoming[s] == 0)
                        ready.push_back(s);
            }
            fprintf(stderr, "renut_cf_census: state machine: %u CF instructions, %s, %s\n", n,
                    loopsOrCalls ? "loops or calls" : "no loops", placed == n ? "acyclic" : "a cycle");

            /*
             * Port 475 (2026-12-01; the idea from ipungsx's condemnedCOx360-Port-Switch, its commit 9fb7c0a, measured on
             * the console: Condemned's post-process shader went from 656 KB of uam code and ~2 s a frame, which faulted
             * the GPU's watchdog, to straight-line code; the census above found 83 such shaders in Project Gotham Racing
             * 3, every state machine shader of it). Jumps back with no loop (the 2005 compilers put a block after the
             * shader's end and jump back from it): the graph is still acyclic, so its CF instructions are put in an
             * order where every edge goes forward (Kahn's algorithm, the lowest index first: an order already forward
             * is kept) and each runs under `if (skipTo <= its position)`, one that goes on to the next instruction
             * setting skipTo to that one's position first, a jump setting it to its target's. The same CF instructions
             * in the same order as the state machine, for every outcome of the jumps and conditional returns; no loop
             * and no switch, so the shader compiler keeps values in registers across them.
             */
            if (!loopsOrCalls && placed == n && n > 0 && AcyclicReorderOn())
            {
                std::vector<uint32_t> incomingAgain(n, 0);
                for (uint32_t k = 0; k < n; ++k)
                    for (uint32_t s : next[k])
                        ++incomingAgain[s];
                std::set<uint32_t> readySet;
                for (uint32_t k = 0; k < n; ++k)
                    if (incomingAgain[k] == 0)
                        readySet.insert(k);
                reorderPosition.assign(n, UINT32_MAX);
                uint32_t at = 0;
                while (!readySet.empty())
                {
                    const uint32_t k = *readySet.begin();
                    readySet.erase(readySet.begin());
                    reorderPosition[k] = at++;
                    for (uint32_t s : next[k])
                        if (--incomingAgain[s] == 0)
                            readySet.insert(s);
                }
                reorderFallsThrough.assign(n, 0);
                for (uint32_t k = 0; k < n; ++k)
                {
                    const auto op = cfs[k].opcode;
                    reorderFallsThrough[k] = op != ControlFlowOpcode::ExecEnd &&
                                             !(op == ControlFlowOpcode::CondJmp && cfs[k].condJmp.isUnconditional);
                }
                reordered = at == n && reorderPosition[0] == 0;
                if (reordered)
                {
                    reorderNext = next;
                    fprintf(stderr, "renut_cf_census: %u CF instructions emitted straight (acyclic reorder)\n", n);
                }
            }
        }
    }
#else
    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : controlFlow)
        {
            uint32_t address = 0;

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                break;

            case ControlFlowOpcode::CondJmp:
            {
                if (cfInstr.condJmp.isUnconditional || cfInstr.condJmp.direction)
                    simpleControlFlow = false;
                else
                    ++ifEndLabels[cfInstr.condJmp.address];

                break;
            }
            }

            if (address != 0)
                instrSize = std::min<uint32_t>(instrSize, address * 12);
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }
#endif

    if (simpleControlFlow)
    {
        out += '\n';
        indentation = 1;
    }
    else if (reordered)  // port 475
    {
        out += "\n\tuint skipTo = 0;\n";
    }
    else
    {
        out += "\n\tuint pc = 0;\n";
        out += "\twhile (true)\n";
        out += "\t{\n";
        out += "\t\tswitch (pc)\n";
        out += "\t\t{\n";
    }

    uint32_t pc = 0;
    // port 475: a CF index's position (past the last: past every position).
    auto positionOf = [&](uint64_t cf) -> uint32_t
    {
        return cf < reorderPosition.size() ? reorderPosition[cf] : uint32_t(reorderPosition.size());
    };

#ifdef RENUT_RECOMP
    forwardOnly = simpleControlFlow && EachCfRunsOnce(cfs, instrCount);  // port 1201
    for (const auto& cfInstr : cfs)
    {
        currentCf = pc;
#else
    controlFlowCode = code;
    instrAddress = 0;

    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : controlFlow)
        {
#endif
            if (reordered)  // port 475
            {
                reorderBlockStart.push_back(out.size());
                println("\tif (skipTo <= {})", positionOf(pc));
                out += "\t{\n";
                indentation = 2;
                if (pc < reorderFallsThrough.size() && reorderFallsThrough[pc])
                    println("\t\tskipTo = {};", positionOf(uint64_t(pc) + 1));  // the next instruction's place
            }
            else if (!simpleControlFlow)
            {
                indentation = 3;
                println("\t\tcase {}:", pc);
            }
            else
            {
                auto findResult = ifEndLabels.find(pc);
                if (findResult != ifEndLabels.end())
                {
                    for (uint32_t i = 0; i < findResult->second; i++)
                    {
                        --indentation;
                        indent();
                        out += "}\n";
                    }
                }
            #ifdef RENUT_RECOMP
                // Inner regions close first (validated nesting), then the
                // enclosing if's then-branch flips to its else-branch.
                if (elseLabels.count(pc) != 0)
                {
                    --indentation;
                    indent();
                    out += "}\n";
                    indent();
                    out += "else\n";
                    indent();
                    out += "{\n";
                    ++indentation;
                }
                // ssasr-nx (2026-11-25): a do-while opens at its head, after the regions closing there.
                if (doLabels.count(pc) != 0)
                {
                    indent();
                    out += "do\n";
                    indent();
                    out += "{\n";
                    ++indentation;
                }
            #endif
            }

            ++pc;

            uint32_t address = 0;
            uint32_t count = 0;
            uint32_t sequence = 0;
            bool shouldReturn = false;
            bool shouldCloseCurlyBracket = false;

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                count = cfInstr.exec.count;
                sequence = cfInstr.exec.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::ExecEnd);
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                count = cfInstr.condExec.count;
                sequence = cfInstr.condExec.sequence;
#if defined(REBLUE_RECOMP) || defined(RENUT_RECOMP)
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecEnd ||
                                cfInstr.opcode == ControlFlowOpcode::CondExecPredCleanEnd);
                // Gate the block on its boolean constant (Xenos cexec bN / cexec !bN); baseline ran it unconditionally.
                {
                    indent();
                    auto findResult = boolConstants.find(cfInstr.condExec.boolAddress);
                    if (findResult != boolConstants.end())
                        println("if ({}{})", cfInstr.condExec.condition ? "" : "!", findResult->second);
                    else
                        println("if ({}BOOL_BIT({}))", cfInstr.condExec.condition ? "" : "!", uint32_t(cfInstr.condExec.boolAddress));
                    indent();
                    out += "{\n";
                    ++indentation;
                    shouldCloseCurlyBracket = true;
                }
#else
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecEnd || cfInstr.opcode == ControlFlowOpcode::CondExecEnd);
#endif
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                count = cfInstr.condExecPred.count;
                sequence = cfInstr.condExecPred.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecPredEnd);
            #ifdef RENUT_RECOMP
                // Gate the block on the predicate (Xenos exec with p0 / !p0).
                indent();
                println("if ({}p0)", cfInstr.condExecPred.condition ? "" : "!");
                indent();
                out += "{\n";
                ++indentation;
                shouldCloseCurlyBracket = true;
            #endif
                break;

            case ControlFlowOpcode::LoopStart:
                if (simpleControlFlow)
                {
                #ifdef RENUT_RECOMP
                    // Xenos loop constants pack count/start/step into i#.xyz, and aL is restored
                    // when a nested loop exits.
                    indent();
                    out += "{\n";
                    ++indentation;
                    indent();
                    println("int aLSaved{} = aL;", loopDepth);
                    indent();
#ifdef RENUT_RECOMP
                    usedLoops.insert(uint32_t(cfInstr.loopStart.loopId));  // halo3-nx
#endif
                    println("aL = i{}.y;", uint32_t(cfInstr.loopStart.loopId));
                    indent();
                    println("for (int loopIteration{0} = 0; loopIteration{0} < i{1}.x; loopIteration{0}++, aL += i{1}.z)",
                        loopDepth, uint32_t(cfInstr.loopStart.loopId));
                    ++loopDepth;
                #else
                    indent();
                #ifdef UNLEASHED_RECOMP
                    print("[unroll] ");
                #endif
                    println("for (aL = 0; aL < i{}.x; aL++)", uint32_t(cfInstr.loopStart.loopId));
                #endif
                    indent();
                    out += "{\n";
                    ++indentation;
                }
                else 
                {
                    out += "\t\t\taL = 0;\n";
                }
                break;

            case ControlFlowOpcode::LoopEnd:
                if (simpleControlFlow)
                {
                #ifdef RENUT_RECOMP
                    if (cfInstr.loopEnd.isPredicatedBreak)
                    {
                        indent();
                        println("if ({}p0) break;", cfInstr.loopEnd.condition ? "" : "!");
                    }
                #endif
                    --indentation;
                    indent();
                    out += "}\n";
                #ifdef RENUT_RECOMP
                    --loopDepth;
                    indent();
                    println("aL = aLSaved{};", loopDepth);
                    --indentation;
                    indent();
                    out += "}\n";
                #endif
                }
                else
                {
                    out += "\t\t\t++aL;\n";
                #ifdef RENUT_RECOMP
                    usedLoops.insert(uint32_t(cfInstr.loopEnd.loopId));  // halo3-nx
                #endif
                    println("\t\t\tif (aL < i{}.x)", uint32_t(cfInstr.loopEnd.loopId));
                    out += "\t\t\t{\n";
                    println("\t\t\t\tpc = {};", uint32_t(cfInstr.loopEnd.address));
                    out += "\t\t\t\tcontinue;\n";
                    out += "\t\t\t}\n";
                }
                break;

            case ControlFlowOpcode::CondJmp:
            {
#ifdef RENUT_RECOMP
                if (simpleControlFlow && noopJumps.count(pc - 1) != 0)  // port 1180
                    break;
                const bool knownTaken = simpleControlFlow && knownTakenJumps.count(pc - 1) != 0;  // fable2-nx
#else
                const bool knownTaken = false;
#endif
                if (cfInstr.condJmp.isUnconditional || knownTaken)
                {
                    // Structured mode: the then-branch exit jump was consumed by
                    // the "} else {" emitted at the next instruction.
                    if (reordered)  // port 475
                    {
                        println("\t\tskipTo = {};", positionOf(cfInstr.condJmp.address));
                    }
                    else if (!simpleControlFlow)
                    {
                        println("\t\t\tpc = {};", uint32_t(cfInstr.condJmp.address));
                        out += "\t\t\tcontinue;\n";
                    }
                }
            #ifdef RENUT_RECOMP
                // ssasr-nx (2026-11-25): a do-while's back edge (pc was advanced past this instruction): the loop
                // repeats while the jump would be taken, the state machine's own condition (no inversion).
                else if (simpleControlFlow && doWhileEnds.count(pc - 1) != 0)
                {
                    --indentation;
                    indent();
                    if (cfInstr.condJmp.isPredicated)
                    {
                        println("}} while ({}p0);", cfInstr.condJmp.condition ? "" : "!");
                    }
                    else
                    {
                        const bool jumpIfSet = cfInstr.condJmp.condition;
                        auto findResult = boolConstants.find(cfInstr.condJmp.boolAddress);
                        if (findResult != boolConstants.end())
                            println("}} while ({}{});", jumpIfSet ? "" : "!", findResult->second);
                        else
                            println("}} while ({}BOOL_BIT({}));", jumpIfSet ? "" : "!", uint32_t(cfInstr.condJmp.boolAddress));
                    }
                }
            #endif
                else
                {
                    indent();
                    if (cfInstr.condJmp.isPredicated)
                    {
                        println("if ({}p0)", cfInstr.condJmp.condition ^ simpleControlFlow ? "" : "!");
                    }
                    else
                    {
#if defined(REBLUE_RECOMP) || defined(RENUT_RECOMP)
                        // Bools expand to BOOL_BIT(N) expressions; negate when the jump fires on a clear bit.
                        const bool jumpIfSet = cfInstr.condJmp.condition ^ simpleControlFlow;
                        auto findResult = boolConstants.find(cfInstr.condJmp.boolAddress);
                        if (findResult != boolConstants.end())
                            println("if ({}{})", jumpIfSet ? "" : "!", findResult->second);
                        else
                            println("if ({}BOOL_BIT({}))", jumpIfSet ? "" : "!", uint32_t(cfInstr.condJmp.boolAddress));
#else
                        auto findResult = boolConstants.find(cfInstr.condJmp.boolAddress);
                        if (findResult != boolConstants.end())
                            println("if ((g_Booleans & {}) {}= 0)", findResult->second, cfInstr.condJmp.condition ^ simpleControlFlow ? "!" : "=");
                        else
                            println("if (b{} {}= 0)", uint32_t(cfInstr.condJmp.boolAddress), cfInstr.condJmp.condition ^ simpleControlFlow ? "!" : "=");
#endif
                    }

                    if (simpleControlFlow)
                    {
                        indent();
                        out += "{\n";
                        ++indentation;
                    }
                    else if (reordered)  // port 475
                    {
                        out += "\t\t{\n";
                        println("\t\t\tskipTo = {};", positionOf(cfInstr.condJmp.address));
                        out += "\t\t}\n";
                    }
                    else
                    {
                        out += "\t\t\t{\n";
                        println("\t\t\t\tpc = {};", uint32_t(cfInstr.condJmp.address));
                        out += "\t\t\t\tcontinue;\n";
                        out += "\t\t\t}\n";
                    }
                }
                break;
            }
            }

            auto instructionCode = code + address * 3;
            
            for (uint32_t i = 0; i < count; i++)
            {
                union
                {
                    VertexFetchInstruction vertexFetch;
                    TextureFetchInstruction textureFetch;
                    AluInstruction alu;
                    struct
                    {
                        uint32_t code0;
                        uint32_t code1;
                        uint32_t code2;
                    };
                };
            
                code0 = instructionCode[0];
                code1 = instructionCode[1];
                code2 = instructionCode[2];
            
                if ((sequence & 0x1) != 0)
                {
                    if (vertexFetch.opcode == FetchOpcode::VertexFetch)
                    {
                        recompile(vertexFetch, address + i);
                    #ifdef RENUT_RECOMP
                        noteIndexWrites(vertexFetch.dstRegister, vertexFetch.dstRegisterAam,  // port 1201
                            getDestSwizzle(vertexFetch.dstSwizzle, lastFullVertexFetch.srcSwizzle) != FetchDestinationSwizzle::Keep);
                    #endif
                    }
                    else
                    {
                    #ifdef UNLEASHED_RECOMP
                        if (textureFetch.constIndex == 10) // g_GISampler
                        {
                            specConstantsMask |= SPEC_CONSTANT_BICUBIC_GI_FILTER;

                            indent();
                            out += "if (g_SpecConstants() & SPEC_CONSTANT_BICUBIC_GI_FILTER)";
                            indent();
                            out += '{';

                            ++indentation;
                            recompile(textureFetch, true);
                            --indentation;

                            indent();
                            out += "}";
                            indent();
                            out += "else";
                            indent();
                            out += '{';

                            ++indentation;
                            recompile(textureFetch, false);
                            --indentation;

                            indent();
                            out += '}';
                        }
                        else
                    #endif
                        {
                            recompile(textureFetch, false);
                        }
                    #ifdef RENUT_RECOMP
                        noteIndexWrites(textureFetch.dstRegister, textureFetch.dstRegisterAm,  // port 1201
                            textureFetch.opcode < FetchOpcode::SetTextureLod &&
                            getDestSwizzle(textureFetch.dstSwizzle, lastFullVertexFetch.srcSwizzle) != FetchDestinationSwizzle::Keep);
                    #endif
                    }
                }
                else
                {
                    recompile(alu);
                #ifdef RENUT_RECOMP
                    if (!alu.exportData)  // port 1201 (an export writes no register)
                    {
                        const uint32_t indexLane = 1u << lastFullVertexFetch.srcSwizzle;
                        noteIndexWrites(alu.vectorDest, alu.vectorDestRelative, (alu.vectorWriteMask & indexLane) != 0);
                        noteIndexWrites(alu.scalarDest, alu.scalarDestRelative, (alu.scalarWriteMask & indexLane) != 0);
                    }
                #endif
                }
            
                sequence >>= 2;
                instructionCode += 3;
            }

            if (shouldReturn)
            {
            #ifdef RENUT_RECOMP
                // The Xenos alpha test (RB_COLORCONTROL function + reference) is
                // read from SharedConstants at runtime rather than baked in as a
                // spec constant, so DXIL pixel shaders need no runtime linking.
                if (isPixelShader)
                {
                    indent();
                    out += "alphaTest(oC0.w, g_AlphaTestFunc, g_AlphaThreshold);\n";
                    // banjo-nx (banjo_gpu_blend_skip, package 27): shader_common.h, banjoBlendSkip.
                    indent();
                    out += "banjoBlendSkip(oC0);\n";
                    // banjo-nx (banjo_gpu_output_trim, package 28): shader_common.h, banjoTrim; after the alpha test
                    // and the blend skip, which read the outputs as the shader made them.
                    for (uint32_t target = 0; target < 4; ++target)
                    {
                        if (pixelOutputs & (PIXEL_SHADER_OUTPUT_COLOR0 << target))
                        {
                            indent();
                            println("oC{0} = banjoTrim(oC{0}, {0}u);", target);
                        }
                    }
                }
                else
            #else
                if (isPixelShader)
                {
                    specConstantsMask |= SPEC_CONSTANT_ALPHA_TEST;

                    indent();
                    out += "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TEST)";
                    indent();
                    out += '{';

                    indent();
                    out += "\tclip(oC0.w - g_AlphaThreshold);\n";

                    indent();
                    out += "}";

                #ifdef UNLEASHED_RECOMP
                    specConstantsMask |= SPEC_CONSTANT_ALPHA_TO_COVERAGE;

                    indent();
                    out += "else if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TO_COVERAGE)";
                    indent();
                    out += '{';

                    indent();
                    out += "\toC0.w *= 1.0 + computeMipLevel(pixelCoord) * 0.25;\n";
                    indent();
                    out += "\toC0.w = 0.5 + (oC0.w - g_AlphaThreshold) / max(fwidth(oC0.w), 1e-6);\n";

                    indent();
                    out += '}';
                #endif
                }
                else
            #endif
                {
                #ifdef UNLEASHED_RECOMP
                    if (!hasMtxProjection)
                #endif
                    {
                    #ifdef RENUT_RECOMP
                        // The host viewport is the draw's D3D viewport, and the position
                        // passes through, unless the viewport transform is off: then it is in
                        // pixels (after what is left of the transform), mapped here to clip
                        // space over the whole render target, y down.
                        // vivapinata-nx (from rr6-nx, vivapinata_user_clip_plane): the plane is in the guest's clip
                        // space, so before anything below changes the position. All zero, as for a draw without a
                        // plane, clips nothing.
                        if (userClipPlane)
                            out += "\toUserClip0 = dot(oPos, g_UserClipPlane);\n";
                        out += "\tif (g_ScreenSpace != 0)\n\t{\n";
                        out += "\t\tfloat2 pixel = oPos.xy * g_ScreenScale + g_ScreenOffset * oPos.w;\n";
                        out += "\t\toPos.xy = pixel * float2(2.0, -2.0) / g_ViewportSize + float2(-1.0, 1.0) * oPos.w;\n";
                        out += "\t}\n";
                        // sasrt-nx (2026-10-20): a backwards depth range done in the shader (g_DepthRemap, shader_common.h): the
                        // host viewport spans 0-1 and z * x + w * y is the guest's depth.
                        out += "\tif (g_DepthRemap.x != 0.0)\n\t\toPos.z = oPos.z * g_DepthRemap.x + oPos.w * g_DepthRemap.y;\n";
                        // For point_sprite_gs: the exported point size (0 when the shader exports
                        // none: the render state's), negative for a killed vertex.
                        out += "\toPointSize = oPts.z != 0.0 ? -1.0 : oPts.x;\n";
                        if (hasVertexKill)
                        {
                            // A negative cull distance at every vertex culls the primitive, as
                            // the GPU drops one whose vertices are all killed. SPIR-V gets no cull
                            // distance (the device does not enable it); a NaN position drops any
                            // primitive with a killed vertex instead.
                            out += "#ifdef __spirv__\n";
                            out += "\tif (oPts.z != 0.0) oPos = asfloat(0x7FC00000u).xxxx;\n";
                            out += "#else\n";
                            out += "\toKill = oPts.z != 0.0 ? -1.0 : 0.0;\n";
                            out += "#endif\n";
                        }
                    #else
                        out += "\toPos.xy += g_HalfPixelOffset * oPos.w;\n";
                    #endif
                    }
                }

                if (simpleControlFlow)
                {
                    indent();
                #ifdef UNLEASHED_RECOMP
                    if (hasMtxProjection)
                    {
                        out += "continue;\n";
                    }
                    else
                #endif
                    {
                        out += "return;\n";
                    }
                }
                else if (reordered)  // port 475
                {
                    out += "\t\treturn;\n";
                }
                else
                {
                    out += "\t\t\tbreak;\n";
                }
            }

            if (shouldCloseCurlyBracket)
            {
                --indentation;
                indent();
                out += "}\n";
            }
            if (reordered)  // port 475: the instruction's block
                out += "\t}\n";
#ifdef RENUT_RECOMP
    }
#else
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }
#endif

    if (reordered)  // port 475
    {
        const size_t n = reorderPosition.size();
        if (reorderBlockStart.size() != n)
        {
            fprintf(stderr, "renut_cf_census: acyclic reorder: %zu CF instructions emitted, %zu ordered\n",
                    reorderBlockStart.size(), n);
            abort();
        }
        const size_t textEnd = out.size();
        std::vector<std::string> blocks(n);
        for (size_t i = 0; i < n; ++i)
        {
            const size_t end = i + 1 < n ? reorderBlockStart[i + 1] : textEnd;
            blocks[reorderPosition[i]] = out.substr(reorderBlockStart[i], end - reorderBlockStart[i]);
        }
        /*
         * pgr3-nx (2026-12-02): the blocks every run reaches,
         * unguarded. A block at position p is reached by every run when no edge of the graph (a fall-through or a jump,
         * in positions) goes from before p to after it and no block before p can end the shader (a `return`, or a
         * jump past the last instruction): every path then passes through p, and the last skipTo set before it is p
         * itself (an edge to an earlier position runs that block first, which sets skipTo again). So its
         * `if (skipTo <= p)` is always true: dropped, the same statements run in the same order. Why it pays: after a
         * jump on a per-pixel predicate skipTo is no longer a constant the compiler folds, and every later block kept
         * a compare and a branch on it to the end of the shader (the world shader ps_484F06FA13023A8A: 15 branches,
         * 18 compares and 32 selects left in its console variants); after an unguarded block skipTo is a constant
         * again. RENUT_REORDER_UNGUARD=0 in the environment keeps every guard.
         */
        static const bool unguardOn = [] {
            const char *v = std::getenv("RENUT_REORDER_UNGUARD");
            return !(v && v[0] == '0');
        }();
        if (unguardOn && reorderNext.size() == n)
        {
            std::vector<uint8_t> crossed(n + 1, 0);  // positions some edge jumps over
            std::vector<uint8_t> exits(n, 0);        // positions whose block can end the shader
            for (size_t k = 0; k < n; ++k)
            {
                const uint32_t from = reorderPosition[k];
                for (uint32_t s : reorderNext[k])
                {
                    const uint32_t to = reorderPosition[s];
                    for (uint32_t q = from + 1; q < to && q < n; ++q)
                        crossed[q] = 1;
                }
                if (cfs[k].opcode == ControlFlowOpcode::CondJmp && uint32_t(cfs[k].condJmp.address) >= n)
                    exits[from] = 1;
                if (k + 1 == n && k < reorderFallsThrough.size() && reorderFallsThrough[k])
                    exits[from] = 1;  // falls on past the last instruction: skipTo past every position
                if (blocks[from].find("return") != std::string::npos)
                    exits[from] = 1;
            }
            uint32_t unguarded = 0;
            bool exitBefore = false;
            for (uint32_t p = 0; p < n; ++p)
            {
                if (p > 0 && !crossed[p] && !exitBefore)
                {
                    const std::string guard = fmt::format("\tif (skipTo <= {})\n", p);
                    if (blocks[p].compare(0, guard.size(), guard) == 0)
                    {
                        blocks[p].erase(0, guard.size());
                        ++unguarded;
                    }
                }
                if (exits[p])
                    exitBefore = true;
            }
            fprintf(stderr, "renut_cf_census: acyclic reorder: %u of %zu blocks reached by every run, unguarded\n",
                    unguarded, n);
        }
        /*
         * pgr3-nx (2026-12-02): chains nested. A guarded block at position q whose only predecessor is the block at
         * q - 1, which goes nowhere else (no jump, no end of the shader), runs exactly when that one runs: q - 1 sets
         * skipTo to q and nothing else can reach q. So q's statements go inside q - 1's block, without q's own test
         * (the same statements in the same order): a run of blocks after a jump on a per-pixel predicate becomes one
         * test instead of one a block. RENUT_REORDER_CHAINS=0 keeps the blocks apart.
         */
        static const bool chainsOn = [] {
            const char *v = std::getenv("RENUT_REORDER_CHAINS");
            return !(v && v[0] == '0');
        }();
        std::vector<std::string> merged;
        if (chainsOn && unguardOn && reorderNext.size() == n)
        {
            std::vector<std::vector<uint32_t>> succ(n), pred(n);
            std::vector<uint8_t> ends(n, 0);
            for (size_t k = 0; k < n; ++k)
            {
                const uint32_t from = reorderPosition[k];
                for (uint32_t s : reorderNext[k])
                {
                    succ[from].push_back(reorderPosition[s]);
                    pred[reorderPosition[s]].push_back(from);
                }
                if ((cfs[k].opcode == ControlFlowOpcode::CondJmp && uint32_t(cfs[k].condJmp.address) >= n) ||
                    (k + 1 == n && k < reorderFallsThrough.size() && reorderFallsThrough[k]) ||
                    blocks[from].find("return") != std::string::npos)
                    ends[from] = 1;
            }
            uint32_t nested = 0;
            for (uint32_t q = 0; q < n; ++q)
            {
                const std::string guard = fmt::format("\tif (skipTo <= {})\n", q);
                const bool guarded = blocks[q].compare(0, guard.size(), guard) == 0;
                const std::string close = "\t}\n";
                const bool chain = q > 0 && guarded && !merged.empty() && pred[q].size() == 1 && pred[q][0] == q - 1 &&
                                   succ[q - 1].size() == 1 && succ[q - 1][0] == q && !ends[q - 1] &&
                                   merged.back().size() >= close.size() &&
                                   merged.back().compare(merged.back().size() - close.size(), close.size(), close) == 0;
                if (chain)
                {
                    std::string& outer = merged.back();
                    outer.resize(outer.size() - close.size());
                    outer += blocks[q].substr(guard.size());  // its own { ... } scope, inside q - 1's
                    outer += close;
                    ++nested;
                }
                else
                {
                    merged.push_back(blocks[q]);
                }
            }
            fprintf(stderr, "renut_cf_census: acyclic reorder: %u blocks nested into the block before them\n", nested);
        }
        else
        {
            merged = std::move(blocks);
        }
        out.resize(reorderBlockStart[0]);
        for (const std::string& b : merged)
            out += b;
    }
    else if (!simpleControlFlow)
    {
        out += "\t\t\tbreak;\n";
        out += "\t\t}\n";
        out += "\t\tbreak;\n";
        out += "\t}\n";
    }
    else
    {
        // Regions closing one past the last instruction never get visited by
        // the loop above; balance their braces here.
        auto findResult = ifEndLabels.find(pc);
        if (findResult != ifEndLabels.end())
        {
            for (uint32_t i = 0; i < findResult->second; i++)
            {
                --indentation;
                indent();
                out += "}\n";
            }
        }
    }

#ifdef UNLEASHED_RECOMP
    if (hasMtxProjection)
        out += "\t}\n";

    if (!isPixelShader && hasMtxProjection)
        out += "\toPos.xy += g_HalfPixelOffset * oPos.w;\n";
#endif

#ifdef RENUT_RECOMP
    // halo3-nx (2026-11-02): the device's loop constants a loop reads, and the registers above r31 a shader uses.
    if (size_t at = out.find(LOOP_CONSTANTS_PLACEHOLDER); at != std::string::npos)
    {
        std::string declarations;
        for (uint32_t loop : usedLoops)
        {
            if (!definedLoops.count(loop))
                declarations += fmt::format("\tint4 i{0} = {1}({0});\n", loop,
                    LoopCountUnsigned() ? "g_LoopConstant" : "g_LoopConstantSigned");  // port 915
        }
        // Registers above the 32 declared below (Xenos has 128). Halo 3's largest shaders use r32 and r33.
        for (uint32_t reg = 32; reg < 128; reg++)
        {
            const std::string name = fmt::format("r{}", reg);
            for (size_t use = out.find(name); use != std::string::npos; use = out.find(name, use + 1))
            {
                const char before = use ? out[use - 1] : ' ';
                const char after = use + name.size() < out.size() ? out[use + name.size()] : ' ';
                if (!isalnum(uint8_t(before)) && before != '_' && !isalnum(uint8_t(after)) && after != '_')
                {
                    declarations += fmt::format("\tfloat4 {} = 0.0;\n", name);
                    break;
                }
            }
        }
        out.replace(at, LOOP_CONSTANTS_PLACEHOLDER.size(), declarations);
    }

    // vivapinata-nx: see allLiterals. Each indexed literal array, up to the first register the shader does not define.
    for (uint32_t base : indexedLiteralBases)
    {
        for (uint32_t reg = base; reg < 256; ++reg)
        {
            const auto literal = std::find_if(allLiterals.begin(), allLiterals.end(), [reg](const auto& l) { return l[0] == reg; });
            if (literal == allLiterals.end())
                break;
            if (std::none_of(cbufLiterals.begin(), cbufLiterals.end(), [reg](const auto& l) { return l[0] == reg; }))
                cbufLiterals.push_back(*literal);
        }
    }
    if (size_t at = out.find(KILL_OUTPUT_PLACEHOLDER); at != std::string::npos)
    {
        out.replace(at, KILL_OUTPUT_PLACEHOLDER.size(),
            // renut-ultimate: the clip distance first, the cull distance last (the host geometry shaders declare only the first).
            std::string(userClipPlane && !isPixelShader ? "\n\t, out float oUserClip0 : SV_ClipDistance0\n" : "") +
            (hasVertexKill ? "\n#ifndef __spirv__\n\t, out float oKill : SV_CullDistance0\n#endif\n" : ""));
    }

#ifdef NFSMW_QUAD_LOD
    // nfsmw-nx (2026-12-09; Deko3D-NFSMW's build 282, its NFSMW_RECOMP): before the predicates are optimised, the
    // derivatives of the whole quad kept without changing any Xenos lane's condition or writes (the medians' grass:
    // the user, 2026-11-07, "al fin se ve igual" as on the Xbox 360).
    if (isPixelShader)
    {
        // Only the symbols the constant table names. Relative accesses stay divergent in the body's analysis.
        std::unordered_set<std::string> quadConstants;
        for (const auto &[reg, info] : float4Constants)
            quadConstants.emplace(reinterpret_cast<const char*>(constantTableData + info->name));
        for (const auto &[reg, name] : boolConstants) quadConstants.emplace(name);
        // Declared by shader_common.h: the draw's UBO and specialisations.
        for (const char *name : {"g_AlphaTestFunc", "g_AlphaThreshold", "g_SpecConstants"})
            quadConstants.emplace(name);
        try { nfsmw_quad_lod::Rewrite(out, quadConstants); }
        catch (const std::exception &error) {
            fmt::println(stderr, "{}", error.what());
            throw;
        }
    }
#endif
    {
        const std::string_view cubeHelper = hasCubeFetch ? "cube" : "cubeValues";
        uint32_t cubeOps = 0;
        for (size_t at = out.find(CUBE_OP_PLACEHOLDER); at != std::string::npos; at = out.find(CUBE_OP_PLACEHOLDER, at))
        {
            out.replace(at, CUBE_OP_PLACEHOLDER.size(), cubeHelper);
            ++cubeOps;
        }
        // pgr3-nx (2026-12-02, the console: 31 of PGR3's pixel shaders kept 256 bytes a pixel in local memory for the
        // array): a shader with a cube fetch whose cube ops each run at most once gets the directions in registers
        // (shader_common.h, CubeMapData): RENUT_CUBE_SLOTS, the number of cube ops in its text (1-16), bounds the slot
        // a cube op writes. Otherwise the array, as before.
        std::string slots;
#ifdef RENUT_RECOMP
        if (hasCubeFetch && cubeOps > 0 && cubeOps <= 16 && CubeRegistersOn() && EachCfRunsOnce(cfs, instrCount))
        {
            slots = "#define RENUT_CUBE_SLOTS " + std::to_string(cubeOps) + "\n";
            fprintf(stderr, "renut_cube_slots: %u cube ops, directions in registers\n", cubeOps);
        }
        // Port 1202 (fh1-nx, KazekiKitten, 2026-12-26: its two environment prefilters, 4,096 fetches a texel, read one
        // direction for all but the first two): each cube op a pass runs takes the array's next place, so in a loop the
        // 17th and every later one was past its end: the write is dropped and the fetch reads outside the array. The place
        // goes round the 16 instead (shader_common.h, cube): the same place as before for the first 16, and right after
        // them as long as at most 16 directions wait for their fetches at once (the compiler fetches right after the op).
        // Only a shader that can pass 16 is told: the others' text stays as it was.
        else if (hasCubeFetch && cubeOps > 0 && CubeWrapOn() && (cubeOps > 16 || !EachCfRunsOnce(cfs, instrCount)))
        {
            slots = "#define RENUT_CUBE_WRAP 1\n";
            cubeWrap = true;
        }
#endif
        if (size_t at = out.find(CUBE_SLOTS_PLACEHOLDER); at != std::string::npos)
            out.replace(at, CUBE_SLOTS_PLACEHOLDER.size(), slots);
    }
    if (size_t at = out.find(REG_GRADIENTS_PLACEHOLDER); at != std::string::npos)  // port 916
        out.replace(at, REG_GRADIENTS_PLACEHOLDER.size(), usesRegGradients ? "\tfloat3 gradH = 0.0;\n\tfloat3 gradV = 0.0;\n" : "");
    // Port 1201: the kept index's variable, and the latches of the full fetches whose minis read it.
    if (size_t at = out.find(FETCH_INDEX_PLACEHOLDER); at != std::string::npos)
        out.replace(at, FETCH_INDEX_PLACEHOLDER.size(), latchedFetches.empty() ? "" : "\tfloat renutFetchIndex = 0.0;\n");
    for (uint32_t n = 1; n <= fullFetchCount; ++n)
    {
        const std::string place = fmt::format("/*renut fetch index {}*/", n);
        if (size_t at = out.find(place); at != std::string::npos)
            out.replace(at, place.size(), latchedFetches.count(n) ? fetchLatches[n - 1] : "");
    }
    if (size_t at = out.find(CONTROL_POINTS_PLACEHOLDER); at != std::string::npos)
    {
        out.replace(at, CONTROL_POINTS_PLACEHOLDER.size(), fetchesControlPoints
            ? "\trenutControlPoints(g_Tessellation, g_VertexFetchSlot(g_Tessellation.w >> 8u), iInstanceId, r1);\n" : "");
    }

    // Port 1149: RENUT_RECOMP_QUAD_GRADIENTS (off), before the predicates are looked at (renut_quad_gradients.h).
    if (isPixelShader && renut_quad_gradients::Mode())
        renut_quad_gradients::g_fetches.fetch_add(renut_quad_gradients::Rewrite(out, renut_quad_gradients::Mode()), std::memory_order_relaxed);

    // banjo-nx (2026-10-17): predicated blocks of register arithmetic as select (banjo_pred_select.h). Off with
    // BANJO_RENUT_PRED_SELECT=0 in the environment of the build (the shader cache is rebuilt).
    if (const char *off = std::getenv("BANJO_RENUT_PRED_SELECT"); !(off && off[0] == '0'))
        banjo_pred_select::g_blocks.fetch_add(banjo_pred_select::Flatten(out), std::memory_order_relaxed);
    // banjo-nx (package 27): the bools the shader tests as specialization constants (banjo_bool_spec.h).
    banjo_bool_spec::Specialise(out);
#endif

    out += "}";
#ifdef RENUT_XENOS_XMUL
    out += products.Summary();  // nfsmw-nx: "// XENOS_PRODUCT guard=mul,mad same=...": the rules this shader used
#endif
}
