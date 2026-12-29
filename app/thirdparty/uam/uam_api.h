#pragma once
// The renderer's view of uam (devkitPro's deko3d shader compiler, vendored here with the patches in
// PATCHES.md): GLSL source in, DKSH bytes out (the same bytes the uam command line tool writes).
//
// NOT thread-safe and NOT reentrant: Mesa's GLSL frontend inside uam keeps one static gl_context and
// global tables, so init() and every compile() must run on ONE thread (the renderer's compile worker).
// That thread needs a large stack (Mesa's parser and nv50_ir recurse deeply: 8 MB on the Switch).
#include <cstdint>
#include <string>
#include <vector>

namespace uam {

enum class Stage { Vertex, TessCtrl, TessEval, Geometry, Fragment, Compute };

struct Result {
    bool ok = false;
    std::vector<uint8_t> dksh;  // a whole .dksh file (header, program header, code, constants); empty on failure
    std::string log;            // everything uam reported for this shader (errors, warnings); may be set when ok
};

// once, before the first compile(). resident_frontend keeps Mesa's built-in GLSL function library and
// type tables alive between compiles (built on the first compile, a few MB); false rebuilds and frees
// them around every compile, as the uam tool does.
void init(bool resident_frontend = true);
// frees what init() and the compiles kept; compile() works again after another init()
void shutdown();

// compiles one stage of a separable program (uam has no linking; every binding must be explicit).
// A compile error, and any fatal error inside Mesa or nv50_ir, returns ok = false with the reason in
// log; it never exits the process.
Result compile(Stage stage, const char* glsl);
// mk9-nx (2026-10-24; port 56): one back-end pass only (pass 16 off for this compile: no CompileBest alternatives), for
// a compile something waits on; about a quarter of a pixel shader's full compile time. Vertex shaders are the same.
Result compileFast(Stage stage, const char* glsl);

// banjo-nx (2026-10-18): banjo-nx's codegen passes (nv50_ir_peephole.cpp): 1 PRMT byte moves, 2 the storage buffer
// offset fold, 4 the shift distribution, 8 the fragment input interpolation cache, 16 choose per fragment shader
// whether 8 pays (default all). Before compiling; the DKSH cache must be one made with the same.
void setBanjoFlags(unsigned flags);
// Port 794: the second word (nv50_ir_peephole.cpp g_banjo_flags2; the PC tool: UAM_BANJO_FLAGS2): 1 dFdy as Mesa had it (uam patch
// 17 undone), 2 patch 19 undone, 4 no check of the colour outputs; 8, 16, 32, 64, 128, 256, 512 patches 20 to 26 undone (ports
// 1203, 1204); 1024 the register rescue from 33 registers (port 1205); 2048 Mesa's wait after an empty block (port 1208 undone),
// 4096 Mesa's second pass of a do-while(false) (port 1209 undone), 8192 Mesa's block walk, which loses a shader's end (port 1759
// undone); 16384 every alternative of a pixel shader is made, also one that can only repeat another (port 1941 undone), 32768
// every pass over the GLSL in every round (port 1942 undone): the same DKSH, so these two are no part of a cache's name.
// Ports 2009 to 2011 (nv50_ir_peephole_lights.inl): 65536 patch 38 undone, 131072 patch 39, 524288 patch 40, 262144 and 1048576 patch 41
// (the pairs, the exports); 2097152 patch 42 made, 4194304 patch 43 made, 8388608 a pixel shader's fetches in it too. 0 by default.
void setBanjoFlags2(unsigned flags);

}  // namespace uam
