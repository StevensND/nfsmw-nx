// renut-ultimate: the switches of the fixes ported into this base from the other ports (see ultimate.h).
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/ab_word.h"  // port 2027
#include "renut_engine/gpu/sasrt_gpu_round.h"  // sasrt-nx's GPU rounds (port 49): PlainFetchesOn reads item 2

#include <atomic>
#include <rex/cvar.h>

// rr6-nx (2026-11-05, 44466322; proved on the console: 3,179,991 -> 3,413,348 samples passed in a frame against the
// emulator's 3,413,797).
REXCVAR_DEFINE_INT32(banjo_deko3d_user_clip_enable, 1, "Banjo/Enhancements",
                     "deko3d renderer (from rr6-nx): the GPU's user clip enable, bit i for clip distance i, written at the start of "
                     "every command list. deko3d never writes it, and on the console every slot then clips: a vertex shader that "
                     "writes only gl_ClipDistance[0] has its triangles cut by its unwritten outputs (holes, missing sky, broken "
                     "cables, a chrome car in Ridge Racer 6). Ryujinx clips only with what a shader writes, so it never shows. "
                     "1: slot 0, the only one the shaders write. -1: left as deko3d leaves it. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// kameo-nx (2026-11-04, 776227708d): the coloured ground patches of Kameo's Badlands.
REXCVAR_DEFINE_BOOL(banjo_renut_const_nan_flush, true, "Banjo/Enhancements",
                    "Float constants that are NaN or infinity reach the shaders as 0 (from kameo-nx, the rule of Kameo: RePowered). "
                    "The console's GPU multiplies anything by 0 to 0 and the host's keeps the NaN: a shader multiplying a register "
                    "the game never wrote as a float by 0 got NaN (coloured patches). Off: the words as they are")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// rr6-nx (2026-11-03, f21694b6): torn meshes and wedges on deko3d.
REXCVAR_DEFINE_BOOL(rr6_strip_markers, true, "Banjo/Enhancements",
                    "From rr6-nx: an indexed strip's restart markers (the all-ones index of the guest format) are kept out of the "
                    "vertex range a draw converts and rewritten to the host format's marker, as the console's GPU cuts the strip "
                    "there. Off, as Renut had it: the marker counted as vertex 65535, the range became the buffer's tail, the host "
                    "indices 32-bit, and 0xFFFF in them restarts nothing on deko3d or Vulkan: torn meshes and wedges. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// rr6-nx (2026-11-03, 9f33ee3f): Ridge Racer 6's bloom and lit surfaces.
REXCVAR_DEFINE_BOOL(rr6_fetch_over_pointer, true, "Banjo/Enhancements",
                    "From rr6-nx: a draw after SetTexture(NULL) samples the texture its fetch constant still holds, as the GPU "
                    "does (it reads the fetch constant, never the device's pointer, and SetTexture(NULL) leaves the constant as it "
                    "was). Off, as Renut had it: the null texture (Ridge Racer 6: its second bloom blur read black and lit surfaces "
                    "came out about a quarter too dark). Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// renut-ultimate (port 63, 2026-11-10; vivapinata-nx's finding: the title logo's dark shadow).
REXCVAR_DEFINE_BOOL(renut_fetch_owner_same_data, true, "Banjo/Enhancements",
                    "With rr6_fetch_over_pointer: a slot after SetTexture(NULL) keeps its last texture only while the fetch "
                    "constant still describes that texture's data (format, address, size, dimension); a fetch of other data is "
                    "sampled as the fetch alone (sasrt_renut_texture_fetch_only), so the old texture's content (a resolve's) is "
                    "kept. Off: the last texture whatever the fetch names (port 04 as it was). Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// renut-ultimate (port 64, 2026-11-10; sasrt-nx's GPU hang: docs/handoff/gpu_hang_1110 there).
REXCVAR_DEFINE_BOOL(sasrt_texture_scale_size_check, true, "Banjo/Enhancements",
                    "From sasrt-nx: a texture over a depth resolve whose image is of another size than its dynamic-resolution "
                    "code's (codes 4 and 6 change their ratio at each step) is made again at its bind; before, its depth words "
                    "were copied into it past its end, and the GPU could hang. false = as before (tests only). Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// kameo-nx (2026-11-04, 71d0abaf; the user's console run: exploded far-away models, broken portraits).
REXCVAR_DEFINE_BOOL(banjo_renut_resolve_clears_both, true, "Banjo/Enhancements",
                    "From kameo-nx: a resolve's clear flags clear both surfaces they name, as on the console (an imposter renderer "
                    "resolving colour with 0x300 expects the depth cleared too). Off clears only the surface resolved")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// kameo-nx (2026-11-03, d4a836ec): found in all 52 of Kameo's 5,861 shaders whose GLSL declares a sampler3D.
REXCVAR_DEFINE_BOOL(banjo_renut_fetch3d_on_2d, true, "Banjo/Renut",
                    "From kameo-nx: a shader's tfetch3D on a 2D fetch constant samples the texture, as the GPU does (the slot is "
                    "bound stacked, which the 3D table's stacked path samples). Off: the 3D table's null texture (Kameo lost the "
                    "sun's glow on its clouds)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// kameo-nx (2026-11-04, 2b378904; the audit against Kameo: RePowered, MIT).
REXCVAR_DEFINE_BOOL(banjo_renut_cull_both, true, "Banjo/Enhancements",
                    "From kameo-nx: PA_SU_SC_MODE_CNTL with both cull bits set culls every face, as on the console (the vertex "
                    "shader still runs). Off draws both faces, as Renut did. Direct3D 12 has no such mode and draws both")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// rr6-nx (2026-11-03, 42516bee).
REXCVAR_DEFINE_BOOL(rr6_depth_bias, true, "Banjo/Enhancements",
                    "From rr6-nx: the game's depth bias (polygon offset) reaches the GPU as dynamic state, set when its words change; "
                    "no value of it makes a pipeline. The units are the emulated GPU's (slope in 1/16 subpixels, the constant in the "
                    "depth format's units rounded away from 0). Off, as Renut had it: no bias (decals z-fight). Needs dynamic depth "
                    "bias (Vulkan, deko3d); Direct3D 12 draws without. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-21; the console's shadow maps).
REXCVAR_DEFINE_BOOL(sasrt_deko3d_depth_resolve, true, "Banjo/Enhancements",
                    "From sasrt-nx: a depth target with hardware compression (banjo_deko3d_depth_compression) is "
                    "decompressed (dkCmdBufResolveDepthValues) before it is read as a texture or copied. Off: a sampled "
                    "depth target reads compressed tiles as garbage on the console (Sonic Transformed's shadow maps: black "
                    "ground in whole cascades). Ryujinx shows nothing either way")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-11-04).
REXCVAR_DEFINE_BOOL(sasrt_deko3d_copy_wait, true, "Banjo/Enhancements",
                    "From sasrt-nx: on deko3d, a texture or render target leaving a copy layout (an upload, a copy, a "
                    "resolve copy) moves with a full barrier, which waits for the copy engine, before the 3D engine reads "
                    "or writes it. Off: a fragment barrier, which waits for the 3D engine only (a draw could read a "
                    "texture the copy engine was still writing; console only)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20).
REXCVAR_DEFINE_BOOL(sasrt_renut_deko3d_clear_new, true, "Banjo/Enhancements",
                    "From sasrt-nx: on deko3d a new colour render target is cleared to 0 once, as the PC back ends give "
                    "it (deko3d images come uncleared: a pass reading what was never drawn read another image's "
                    "leftovers). Off: as Renut had it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20); pacman-nx (2026-11-02) and halo3-nx as banjo_renut_volume_stacked.
REXCVAR_DEFINE_BOOL(sasrt_renut_deko3d_volume_as_array, true, "Banjo/Enhancements",
                    "From sasrt-nx: on deko3d a single-level volume (3D) texture of two slices or more is held as a 2D "
                    "array of its slices and sampled through the shaders' stacked path (colour-grading LUTs), not as a "
                    "deko3d 3D image. The patched Ryubing's copy engine ignores Z (every slice lands on slice 0). The "
                    "same picture on the console, two fetches for one where a LUT is read. Off: a 3D image")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// vivapinata-nx (2026-11-03, 6eecb25a).
REXCVAR_DEFINE_BOOL(banjo_deko3d_vs_kill_and, true, "Banjo/Enhancements",
                    "From vivapinata-nx: on deko3d a vertex kill drops a primitive only when all its vertices are killed, "
                    "as the GPU and D3D12 do (constant 914: the pixel shader discards; needs a shader package made with "
                    "deko3d_glsl_opt.py's vskill pass). Off: any killed vertex drops the primitive (Viva Pinata's ground "
                    "layers ended in hard steps). Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// vivapinata-nx (2026-11-03, fe12c548).
REXCVAR_DEFINE_BOOL(banjo_renut_export_only_draws, true, "Banjo/Enhancements",
                    "From vivapinata-nx: a multipass vertex shader's draw (export mode 7) rasterizes nothing, as on the "
                    "Xbox 360: it only exports to memory. Off, as Renut had it: drawn (Viva Pinata's white undercoat on "
                    "distant creatures)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// vivapinata-nx (2026-11-03, fe12c548).
REXCVAR_DEFINE_BOOL(banjo_renut_vertex_finite, true, "Banjo/Enhancements",
                    "From vivapinata-nx: single 32-bit float vertex elements have infinities and NaNs made the largest "
                    "finite value: on the Xenos 0 times anything is 0, so they make no NaN there. Off, as Renut had it "
                    "(Viva Pinata's distant creatures draw dark)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-07): see VertexHalvesOnePassOn.
REXCVAR_DEFINE_BOOL(renut_vertex_halves_one_pass, true, "Renut",
                    "Renut's renderer: a vertex stream whose elements are all copied with their 16-bit halves swapped "
                    "back (and laid out as the guest's) converts in one pass straight into upload memory, as a stream "
                    "of plain copies does, instead of element by element through a chunk and a copy out. The same "
                    "bytes (the endian mode ^ 3). false: the chunked pass")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// vivapinata-nx (2026-11-04, e242c74b).
REXCVAR_DEFINE_BOOL(vivapinata_edram_clear_overlap, true, "Banjo/Enhancements",
                    "From vivapinata-nx: a colour clear that covers every tile of a target at the same EDRAM base in another "
                    "layout (samples, pitch) also clears that target as far as a resolve can tell, as on the console: done "
                    "only when a resolve reads it before anything writes to it (Viva Pinata's fades blank their mask this "
                    "way). Off, as Renut had it: the layouts kept apart")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// rr6-nx (2026-11-02, 5da4b39f).
REXCVAR_DEFINE_BOOL(rr6_depth_covers_colour, true, "Banjo/Enhancements",
                    "From rr6-nx: a depth target smaller than the colour target bound over it grows to that size, once "
                    "(Ridge Racer 6 draws 1440x800 over a depth surface made 1280x720, which the console's EDRAM allows). "
                    "Off: black bars on Direct3D 12 and device lost on Vulkan. Runs only when the targets change")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// keflings-nx (2026-10-30, cd71f403).
REXCVAR_DEFINE_BOOL(keflings_renut_missing_input_w1, true, "Banjo/Enhancements",
                    "From keflings-nx: vertex shader inputs the vertex declaration does not provide read (0, 0, 0, 1), as a "
                    "missing component does (D3D), instead of zeros (Keflings' models read a COLOR0 alpha they do not "
                    "declare). Off: zeros, as Renut had it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 899 (ncaa14-nx, 2026-12-09, finding 23).
REXCVAR_DEFINE_BOOL(ncaa14_deko3d_zero_stream_slot, true, "Banjo/Renut",
                    "deko3d renderer: the missing-input stream (keflings_renut_missing_input_w1's (0, 0, 0, 1)) on the "
                    "highest of vertex buffers 0-15 its layout leaves free, instead of slot 16, which deko3d does not "
                    "have: its elements were left a constant zero there (NCAA's facemasks, skinned by blend weights "
                    "their declaration lacks, collapsed). Off: slot 16, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// halo3-nx (2026-11-02, ca6c7fc8).
REXCVAR_DEFINE_BOOL(halo3_renut_loop_constants, true, "Banjo/Enhancements",
                    "From halo3-nx: the device's loop constants (i0-i31) reach the shaders (shared constants 1360-1487), "
                    "for the loops a shader does not define itself (Halo 3's materials loop on counts set per draw). Off: "
                    "not written (such loops read zeros)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// rr6-nx (2026-11-03, 45bbd0e09c) and vivapinata-nx (f346dd4963), for every vertex shader here.
// ilomilo-nx (2026-11-25): the host geometry shaders without the clip distance where the vertex shader writes none.
REXCVAR_DEFINE_BOOL(ilomilo_renut_gs_no_clip, true, "Banjo/Enhancements",
                    "From ilomilo-nx: rectangle lists and point sprites drawn by a draw whose vertex shader writes no "
                    "clip distance (sasrt_gpu_clip_spec: no user clip plane set) go through geometry shaders that write "
                    "none either (rectangle_list_noclip_gs, point_sprite_noclip_gs). The usual ones passed the vertex "
                    "shader's unwritten output on as their clip distance: the console's clip slot is off for those "
                    "draws (plume_deko3d noUserClip) and ignores it, but Ryujinx clips with what the last stage writes "
                    "and cut ilomilo's depth-of-field rectangles into wedges (the tiles' clear colours in the picture). "
                    "Same pixels on the console, fewer outputs a vertex. Off: the usual geometry shaders for every draw")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1148 (gracemeria-nx, 2026-12-26): see shaders/host/point_sprite_gs.hlsl.
REXCVAR_DEFINE_BOOL(renut_point_lean_gs, true, "Renut",
                    "deko3d renderer (from gracemeria-nx): point sprites whose pixel shader reads only the fog and the point "
                    "coordinate go through a geometry shader that writes only those (Ace Combat 6's city impostors: 28 draws, "
                    "5.8 ms of a combat frame with every interpolator written for each corner). Same pixels. false: the usual "
                    "geometry shader for every point sprite. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ilomilo-nx (2026-11-25; renut-ultimate port 289): PA_CL_CLIP_CNTL's clip_disable honoured (render/draw.cpp
// MakeKey, render/pipeline.cpp), and depth clamping for rectangle lists. Both tried for ilomilo's wedges in Ryujinx
// (port 284 was the cause); neither changed its picture. Off: every draw clipped, as before.
REXCVAR_DEFINE_BOOL(ilomilo_renut_clip_disable, false, "Banjo/Enhancements",
                    "From ilomilo-nx: a draw whose PA_CL_CLIP_CNTL has clip_disable (bit 16) set is not clipped at the "
                    "near and far planes: its depth is clamped instead, as the Xenos does not clip it. Off (the "
                    "default): every draw clipped, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ilomilo_renut_rect_depth_clamp, false, "Banjo/Enhancements",
                    "From ilomilo-nx: rectangle lists (the Xenos' screen-space rectangles) clamp depth instead of being "
                    "clipped at the near and far planes; a rectangle inside the depth range gives the same pixels "
                    "either way. Off (the default): clipped as every other draw")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx 1.0.2 (2026-11-26, GitHub issue #9; renut-ultimate port 329): the XMA frame cache under the memory governor.
REXCVAR_DEFINE_BOOL(blur_xma_cache_governor, true, "Banjo/Enhancements",
                    "From blur-nx: while the memory governor (sasrt_memory_governor) sees memory low, the XMA frame "
                    "cache (banjo_xma_frame_cache_mb) is held at half its size and evicted down to it at once, a quarter "
                    "while critical, and whole again with twice the low marks free (Blur's 384 MB cache filled the heap "
                    "the GPU region needed over a session of races). Off: the cvar's size always, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(rr6_user_clip_plane, true, "Banjo/Enhancements",
                    "From rr6-nx and vivapinata-nx: the game's user clip plane 0 (SetClipPlane, PA_CL_CLIP_CNTL bit 0) reaches the "
                    "vertex shaders, as the GPU clips with it (Ridge Racer 6's car reflections, Viva Pinata's water). Every vertex "
                    "shader made by this base writes the distance; a draw without a plane gives zeros. Off: zeros always (no clipping)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20); halo3-nx's gamma fetch (094a0011) is the same curve.
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_signs, true, "Banjo/Enhancements",
                    "From sasrt-nx and halo3-nx: a texture component the fetch constant marks gamma reads through Xenos' "
                    "piecewise-linear gamma to linear, and one marked unsigned biased as 2x - 1, in the shader after "
                    "filtering, as the emulated GPU does (gamma textures read as linear made Halo 3 far too bright). Off: as "
                    "the host format reads them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_exp_adjust, true, "Banjo/Enhancements",
                    "From sasrt-nx: a texture fetch constant's exponent adjust: the fetched value times 2^adjust, as the "
                    "console's fetch scales its result (Sonic Transformed's FXAA reads its input with -1 and -2: white "
                    "outlines without). Off: ignored")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_int_format, true, "Banjo/Enhancements",
                    "From sasrt-nx: a 3D, cube or stacked fetch whose fetch constant asks for the integer number format "
                    "reads a 16- or 8-bit normalized texture as its integers (0..65535, 0..255), as the hardware does "
                    "(Sonic Transformed's lighting volumes). Off: normalized")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 569 (2026-12-06; the exact form of fnv-nx's integer texture scale; render/texture_int_rule.h).
REXCVAR_DEFINE_BOOL(renut_texture_int_exact, true, "Banjo/Enhancements",
                    "A texture fetch whose fetch constant asks for the integer number format reads the stored integers "
                    "exactly (0-255, 0-65535, -127..127), in every dimension, as the 360 does: formats whose components "
                    "have one width, on the format's own UNORM / SNORM view (others read normalized). Needs a shader "
                    "package made with port 569 for the exact 2^n - 1 (an older one reads 2^n). false: "
                    "sasrt_renut_texture_int_format's form (3D, cube and stacked fetches times 2^n; 2D normalized)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// halo3-nx (2026-11-03, 094a0011).
REXCVAR_DEFINE_BOOL(halo3_renut_target_gamma_bias, true, "Banjo/Enhancements",
                    "From halo3-nx: a colour target of the guest's gamma format has its writes gamma-encoded (Xenos' piecewise-"
                    "linear curve), and a target's colour exponent bias scales the alpha written, as the GPU does (Vulkan and "
                    "deko3d; Halo 3's menu was nearly transparent without the bias). Off: written as the host format takes them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-17, the menu backdrop): with halo3_renut_target_gamma_bias, the colour channels scaled by the target's
// colour exponent bias as well (shader_common.h banjoTrim, constant 927; render/pipeline.cpp).
REXCVAR_DEFINE_BOOL(blur_renut_target_bias_rgb, true, "Banjo/Enhancements",
                    "A colour target's exponent bias (RB_COLOR_INFO) scales the colour a pixel shader writes as well as its "
                    "alpha, as the GPU scales all of it (Vulkan and deko3d; needs halo3_renut_target_gamma_bias). Blur's menu "
                    "backdrop was black without it: its blur passes draw into targets of bias 5. Off: the alpha alone, as "
                    "halo3-nx did")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20).
REXCVAR_DEFINE_BOOL(sasrt_renut_fixed16_float, true, "Banjo/Enhancements",
                    "From sasrt-nx: Xenos' 16-bit fixed-point render targets (k_16_16, k_16_16_16_16; -32..32) as FP16. Off: "
                    "SNORM, which clips at 1 (Sonic Transformed's HDR scene: no highlights, the exposure washes the frame out)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_renut_fixed16_clamp, true, "Banjo/Enhancements",
                    "From sasrt-nx: a resolve of a 16-bit fixed-point target (held as FP16) clamps to -32..32, the range the "
                    "console stores (unclamped, Sonic Transformed's highlights fed the bloom and exposure: pale and hazy)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 938 (mua2-nx d16a208d, 2026-12-13, the user's shadow speckle on car hoods; captures 2026-12-13_2100): MUA2's variance shadow
// maps are k_16_16 targets of exp bias 5 (depth in R, depth squared in G, up to 32). FP16 keeps 11 bits there (a step of
// 1/64 above 16, the console's is 1/1024), so depth squared minus depth squared is noise on surfaces near their caster.
// OFF here (mua2-nx has it on): twice the memory and bandwidth of FP16 for every game's k_16_16 and k_16_16_16_16 targets.
REXCVAR_DEFINE_BOOL(mua2_fixed16_fp32, false, "Banjo/Enhancements",
                    "mua2-nx: with sasrt_renut_fixed16_float, Xenos' 16-bit fixed-point targets (and the textures resolved "
                    "from them) as FP32 rather than FP16: every console value (steps of 1/1024 in -32..32) held, not "
                    "rounded to 11 bits (MUA2's variance shadow maps: speckled shadows on car hoods). Near-exact: a "
                    "little finer than the console, which rounds each write to its grid. Twice the memory of FP16. "
                    "false: FP16, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 939 (mua2-nx d16a208d, 2026-12-14, the busiest fight's GPU: 33 to 36 ms a frame, the shadow targets' resolves 3.5 to 3.9 ms with
// FP32 against 1.8 with FP16): the same 16-bit fixed-point targets held as SNORM16, each value divided by 32 (the console's
// -32..32 in -1..1, a step of 32/32767 where the console's is 32/32768), so half the memory traffic of FP32 at the
// console's precision. The draw's colour exponent bias goes in less 5 (constant 925), a clear's colour divided by 32,
// a resolve copies the target as it is into a destination of its format, and a fetch of that destination takes
// 5 + the resolve's exponent bias more in its exponent (the shaders' per-binding exponent word): the shader reads
// what it read from FP32. A resolve into a destination of another format scales by 2^(bias + 5) instead. k_16_16
// only: a biased draw's alpha is saturated (shader_common.h banjoTrim) and an unbiased one's is not, so the four-channel
// k_16_16_16_16 stays FP16 (or FP32 with mua2_fixed16_fp32). OFF here (mua2-nx has it on).
REXCVAR_DEFINE_BOOL(mua2_fixed16_snorm, false, "Banjo/Enhancements",
                    "mua2-nx: with sasrt_renut_fixed16_float, Xenos' two-channel 16-bit fixed-point targets (k_16_16) and "
                    "the textures resolved from them as SNORM16 holding the value / 32 rather than FP16 or FP32: the console's precision "
                    "(steps of 32/32767 where the console's are 1/1024) at half FP32's memory traffic (MUA2's shadow maps). "
                    "Near-exact. Takes the place of mua2_fixed16_fp32 for k_16_16 when on. false: as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20). renut-ultimate (2026-11-20, port 202): OFF by default under the rule of 2026-11-11
// (docs/off-by-default.md section 1). S4ep1-nx (github.com/FurryLilManChild/S4ep1-nx, GPL-3.0, its 36c65f40) found it
// draws Sonic 4's title sky white: its reflection pass draws a resolved depth back as colour into EDRAM the main pass's
// depth target shares, and taken as the depth every sky and island draw above the horizon failed; its PC A/B with it
// off gives the console's picture. Katamari never reaches it. sasrt-nx, which it was made for, sets it in its toml.
REXCVAR_DEFINE_BOOL(sasrt_renut_depth_restore, false, "Banjo/Enhancements",
                    "From sasrt-nx: the EDRAM depth restore: a depth target bound over the EDRAM a 32-bit colour target wrote "
                    "since takes its words as its depth, as on the console, where they are one memory (a game drawing a "
                    "resolved depth back as colour to restore it). Off: the depth target keeps its own")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20).
REXCVAR_DEFINE_BOOL(sasrt_renut_reverse_depth_remap, true, "Banjo/Enhancements",
                    "From sasrt-nx: a viewport whose depth range runs backwards (MinZ 1, MaxZ 0) on the PC's back ends: the "
                    "host viewport spans 0-1 and the vertex shader writes the guest's depth (Direct3D 12 cannot take a "
                    "backwards range). deko3d takes it as it is. Off: the range as the game gives it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// kameo-nx (2026-11-04, fbbcdd3a).
REXCVAR_DEFINE_INT32(banjo_renut_split_frame_mb, 192, "Banjo/Enhancements",
                     "From kameo-nx: a frame that has written this much of its upload ring is split: what it drew so far "
                     "finishes on the GPU and the next ring slot takes over, nothing presented. The same picture. 0: off, and "
                     "a big level's first frames can run the console out of memory (deko3d)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-21).
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_keep_on_signs, true, "Banjo/Enhancements",
                    "From sasrt-nx: a texture bound through a fetch constant that differs from the one it was made with only "
                    "in the component signs (gamma, biased, unsigned; not all-signed against not) is kept: the signs are "
                    "applied when sampling (sasrt_renut_texture_signs). Off: retired and made and uploaded again")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-21).
REXCVAR_DEFINE_BOOL(sasrt_renut_constant_f4_pending, true, "Banjo/Enhancements",
                    "From sasrt-nx: constants a game writes through D3DDevice_BeginShaderConstantF4 stay pending for the draw "
                    "(the original clears their bits: the ring has them), so a worker's recorded draw takes them from its own "
                    "device instead of the title device's. Needs the game's hook calling KeepConstantF4Pending (guest/"
                    "command_buffers.h). Off: as the original leaves them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-30).
REXCVAR_DEFINE_BOOL(sasrt_renut_resolve_readback, true, "Banjo/Enhancements",
                    "From sasrt-nx: a resolve into a 1x1 32-bit float texture (an average scene luminance) is also copied back "
                    "to its guest memory when its frame's GPU work is done, where the game's CPU locks and reads it (Sonic "
                    "Transformed's glow scales by it). Off: the CPU reads what the memory held (0 there: every glow 20x too dark)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-21).
REXCVAR_DEFINE_BOOL(sasrt_renut_exports_held, true, "Banjo/Enhancements",
                    "From sasrt-nx: memexport results (GPU-skinned meshes) are kept on the host after their write-back to "
                    "guest memory, and a vertex stream inside one reads them: recorded draws of them can replay a frame "
                    "after the export, when the game has already cleared that memory for its next export (Sonic "
                    "Transformed's meshes collapsing to a point). Off: guest memory")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-10-20, 2026-10-29).
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_fetch_only, true, "Banjo/Enhancements",
                    "From sasrt-nx: a texture fetch constant set without SetTexture (no header pointer in the device: how "
                    "Sonic Transformed binds its textures) is sampled as the GPU reads it, its own texture keyed by its "
                    "base address. Off: such a slot samples the null texture")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_memo_fetch_only, true, "Banjo/Enhancements",
                    "From sasrt-nx: a texture slot bound by its fetch constant alone (sasrt_renut_texture_fetch_only) is "
                    "answered by the texture memo, keyed by its fetch words, instead of a bind at every draw. Same "
                    "words (the verify switch below). Off: every such slot bound at every draw")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_renut_texture_memo_fetch_only_verify, false, "Banjo/Enhancements",
                    "Diagnostics (sasrt_renut_texture_memo_fetch_only): every memo answer for a slot without a header "
                    "pointer is bound again and its words compared; the counts are logged every 262,144 answers and the "
                    "first differences in full")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// renut-ultimate (audit, 2026-11-07).
REXCVAR_DEFINE_BOOL(ultimate_renut_replay_inherit_same, true, "Banjo/Enhancements",
                    "renut-ultimate: a replay whose running device holds every word the recording did not set as the "
                    "recording had it keeps the record's answers (resource objects, shadow sort, packet keys, slot "
                    "extents), which banjo_renut_replay_inherits turns off for every replay otherwise. The same device "
                    "either way. Off: every replay with banjo_renut_replay_inherits takes the slow path")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// renut-ultimate (audit, 2026-11-07).
REXCVAR_DEFINE_BOOL(ultimate_renut_held_exports_guard, true, "Banjo/Enhancements",
                    "renut-ultimate: a kept export (sasrt_renut_exports_held) that the game's CPU has written other "
                    "data over since its write-back is read from guest memory again; a clear (zeros, or one vertex "
                    "repeated) still reads the kept results. Off: the kept results for four frames, as in sasrt-nx")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// renut-ultimate (port 44, 2026-11-08): sasrt-nx's design of the same day (its GPU round, item 2), measured by rr6-nx on
// the console: port 25's per-fetch sign path folded away per pipeline where the draw's fetch constants have none of it.
// Ridge Racer 6's race on the ultimate renderer drew 3.2 ms a frame more on the GPU without it (its pixel shaders weighted
// by GPU time 3.8 times the instructions: about 120 more per texture fetch, and more registers); with it, its game passes
// are as rr6-nx's master build draws them (main pass 7.89 ms against 7.89). Since sasrt-nx's GPU rounds came in (port 49,
// 2026-11-08, night): the key is the round's item 2 (sasrt_gpu_round.cpp defines it; A/B target 92), read through it.

// renut-ultimate (port 47, 2026-11-08): rr6-nx's lock-free answer to "is this address one of Renut's objects".
REXCVAR_DEFINE_BOOL(rr6_records_lockfree, true, "Banjo/Enhancements",
                    "From rr6-nx: records::Lookup and OwnsHeader answered from a table over the record heap, "
                    "without locks (a byte per 16-byte granule, marked under the existing locks). Ridge Racer 6's "
                    "drawing thread spent about 30 % of its time on the console in the read-write lock's unlock "
                    "behind them. The same answers. Off: the locked set and map")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(renut_deko3d_sunk_clears, true, "Renut/Enhancements",
                    "Port 1289, deko3d renderer: a clear of a multisampled target is sent when the target is next used and not "
                    "before, and never when another clear covers it first (a tiled frame's last resolves clear every strip, then "
                    "the next pass clears the whole target again). The same pixels. Katamari at 4x, console: 1 ms less GPU a frame. In-run "
                    "A/B 664")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_sunk_stencil, true, "Renut/Enhancements",
                    "Port 1530, with renut_deko3d_sunk_clears: the stencil half of a depth target's clear waits for a draw that tests the "
                    "stencil, and is never sent when the next clear comes first (most passes never look at it); the depth half goes as "
                    "before. The same pixels. The console's own bench: 0.21 of the 0.28 ms such a clear takes at 1280x720, 4x. In-run "
                    "A/B 630")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_covered_clears, true, "Renut/Enhancements",
                    "Port 1545, with renut_deko3d_sunk_clears: a clear of a colour target without multisampling waits for the target's next "
                    "use too, and is never sent when that is a draw proven to write every pixel of it (a pass that clears its target "
                    "and then copies a whole picture into it). The same pixels. In-run A/B 670")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1546 (render/swap_target_rule.h). Off: it takes the display's next image a pass earlier than the present does, and shows a picture
// no present shader wrote (the same texels), so it is a choice until the console has shown both to be right.
REXCVAR_DEFINE_BOOL(renut_draw_into_swap_image, false, "Renut/Enhancements",
                    "Port 1546, deko3d: the pass whose picture is presented is drawn straight into the display's image, and the present copies "
                    "nothing: only where the frame is shown one to one, without a gamma ramp, frame generation or an overlay, and has "
                    "been drawn in the same place for some frames. The same pixels. Its image is taken from the display before that "
                    "pass, not at the present. In-run A/B 671. false: as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-08): sasrt_deko3d_depth_resolve's decompress only when something reads the target.
REXCVAR_DEFINE_BOOL(ultimate_deko3d_depth_resolve_lazy, true, "Banjo/Enhancements",
                    "renut-ultimate: with sasrt_deko3d_depth_resolve, a compressed depth target leaving the bind point (or "
                    "bound at the end of a list) is decompressed only when something reads it: when it next moves to a "
                    "read layout, or before it is bound through another view. The same pixels; a game that reads no "
                    "depth pays nothing (Ridge Racer 6 paid 0.46 ms a frame on the console for the eager form). Off: "
                    "decompressed at every unbind, as in sasrt-nx")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx (2026-11-11, port 75; its formats batch, docs/360-precision-differences.md there): where the renderer kept
// more than the Xenos did at a speed cost, or less than it keeps. Universal (any game's targets and textures of these
// formats). Rows 6, 8, 10, 74, 93.
REXCVAR_DEFINE_BOOL(renut_format_10bit_exact, true, "Banjo/Enhancements",
                    "From sasrt-nx: Xenos 2_10_10_10 render targets and textures in the host's 10:10:10:2 format (the "
                    "console's own 32 bits a pixel, the same values) instead of 16 bits a channel; their resolves "
                    "follow. Off: 16 bits a channel, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-11, port 75; its formats batch, found on the way).
REXCVAR_DEFINE_BOOL(renut_format_edram_as_variants, true, "Banjo/Enhancements",
                    "From sasrt-nx: the Xenos target formats 2_10_10_10_AS_10_10_10_10 and 2_10_10_10_FLOAT_AS_16_16_16_16 "
                    "as 10:10:10:2 (16 bits a channel without renut_format_10bit_exact) and FP16; off: 8-bit RGBA, as "
                    "before (less than the console keeps)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-11, port 75; its formats batch, rows 7, 66, 73, 95, 96).
REXCVAR_DEFINE_BOOL(renut_format_7e3_rg11b10, false, "Banjo/Enhancements",
                    "From sasrt-nx, NOT exact: Xenos 7e3 targets (2_10_10_10_FLOAT) as 11:11:10 float, half FP16's "
                    "bytes. No alpha (the 7e3's 2 bits read as 1) and one mantissa bit less on red and green, two on "
                    "blue; more range. Off: FP16")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-11, port 75; its formats batch, row 26).
REXCVAR_DEFINE_BOOL(renut_depth_float_no_stencil, false, "Banjo/Enhancements",
                    "From sasrt-nx, a speed trade: Xenos float depth targets (D24FS8) as 32-bit float depth without a "
                    "stencil plane (half the bytes of D32F_S8). Stencil on them then does nothing: the first uses are "
                    "logged (renut_diag_formats). Off: D32F with stencil")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-11, port 75; its formats batch, row 38).
REXCVAR_DEFINE_BOOL(renut_float32_point_filter, true, "Banjo/Enhancements",
                    "From sasrt-nx: 32-bit float textures point-sampled whatever the sampler asks, as the Xenos (which "
                    "cannot filter them) samples them; off: filtered linearly when asked")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-11, port 75; its formats batch, the diagnostic).
REXCVAR_DEFINE_BOOL(renut_diag_formats, true, "Banjo/Enhancements",
                    "From sasrt-nx, diagnostic, logging only: the first targets and textures of each format a session "
                    "makes (guest and host formats), the first stencil use on each depth target, the first float "
                    "textures asked for linear filtering")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// dishonored-nx (2026-10-31; port 104): tiled textures uploaded with an all-zero level watched until their data comes in.
REXCVAR_DEFINE_BOOL(dishonored_renut_zero_level_recheck, true, "Banjo/Enhancements",
                    "From dishonored-nx: a tiled texture with a level whose guest data was all zeros at its upload (the "
                    "game streams the small levels in after the first bind, where the sampled content check does not "
                    "look) has its whole data hashed every 8 frames, at most 24 textures a frame, until it changes, then "
                    "is uploaded again (black walls and heads at a distance in Dishonored). Off: the sampled check only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// dishonored-nx (2026-10-30; port 101): vertex fills and fetch data copies read only committed guest memory.
REXCVAR_DEFINE_BOOL(dishonored_renut_vertex_readable_check, true, "Banjo/Enhancements",
                    "From dishonored-nx: a vertex stream fill or fetch data copy whose range runs past the guest memory "
                    "the game committed converts the committed part and zeros the rest, where the read faulted the render "
                    "thread before (the Xbox 360's GPU reads whatever is there). Each fill asks the heap's page table (its "
                    "lock and a walk over the range's pages). Off: the whole range read as before. The Switch only (the "
                    "PC's heaps are not a plain offset from the base)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// dishonored-nx (2026-10-31; port 106): a 2_10_10_10_FLOAT (7e3) target's pixel shader output clamped to the 7e3 range.
REXCVAR_DEFINE_BOOL(dishonored_renut_clamp_7e3, true, "Banjo/Enhancements",
                    "From dishonored-nx: a pixel shader drawing into a 2_10_10_10_FLOAT (7e3) target with exponent bias 0 "
                    "clamps that output to the 7e3 range (colour 0 to 31.875, alpha 0 to 1, NaN to 0), as the Xenos stores "
                    "it. The host target is 16-bit float, which kept negative light passes (black walls in Dishonored) and "
                    "highlights far above the range (a washed-out frame). Needs the shader package with the clamp7e3 pass "
                    "(constant 990). Blending past the range is not clamped. Off: the output as the shader computes it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// dmc_devil-nx (517b4928, DMC-11, "Lilith DOF blowout"; its notes: banjoTrim "clamped alpha to 0..1 even on wide-alpha
// float/HDR EDRAM formats 5 and 7 (color_exp_bias != 0)"). A colour target of RB_COLOR_INFO format 16_16_16_16 (5) or
// 16_16_16_16_FLOAT (7) holds an alpha wider than 0..1, which the GPU scales by the exponent bias like the colour; the
// shader's saturate (banjoTrim, shader_common.h) cut UE3's half-resolution depth-of-field weights (biased, divided back
// by the resolve) to 1. render/draw.cpp SasrtSpecWordsOf: sasrt_words[7] bits 24-27 for such written targets;
// render/pipeline.cpp: constant 927 bits 4-7; banjoTrim leaves those targets' alpha unclamped only in a GLSL package made
// with DMC_TARGET_WIDE_ALPHA=1 in the translator's environment (XenosRecomp). deko3d only. A picture change: off.
REXCVAR_DEFINE_BOOL(dmc_renut_target_wide_alpha, false, "Banjo/Renut",
                    "From dmc_devil-nx: a pixel shader drawing into a 16_16_16_16 or 16_16_16_16_FLOAT target with a "
                    "colour exponent bias keeps its biased alpha unclamped (the console stores it in the target's wide "
                    "alpha) instead of saturating it to 1. Needs the GLSL package made with DMC_TARGET_WIDE_ALPHA=1 and "
                    "blur_renut_target_bias_rgb. New pipeline variants (rebuild the DKSH cache). false: as before. "
                    "Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace banjo::renut_gpu {
// Port 1441: the answers of ultimate.h's RENUT_ULT_SWITCH switches, and what their first ask does.
constinit uint8_t g_ult_switches[kUltSwitchCount] = {};
[[gnu::cold, gnu::noinline]] static bool UltLate(UltSwitch s, bool on) {
  uint8_t none = 0;  // two threads at their first ask: the first to write decides, for both
  std::atomic_ref<uint8_t> answer(g_ult_switches[s]);
  answer.compare_exchange_strong(none, on ? 2 : 1, std::memory_order_relaxed);
  return answer.load(std::memory_order_relaxed) == 2;
}
int Deko3DUserClipEnable() { return REXCVAR_GET(banjo_deko3d_user_clip_enable); }
bool ConstNanFlushOnRead() {
  static const bool on = REXCVAR_GET(banjo_renut_const_nan_flush);
  return on;
}
bool StripMarkersOn_late_() {
  return UltLate(kUlt_StripMarkersOn, REXCVAR_GET(rr6_strip_markers));
}
bool FetchOverPointerOn() {
  static const bool on = REXCVAR_GET(rr6_fetch_over_pointer);
  return on;
}
bool FetchOwnerSameDataOn() {
  static const bool on = REXCVAR_GET(renut_fetch_owner_same_data);
  return on;
}
bool TextureScaleSizeCheckOnRead() {
  static const bool on = REXCVAR_GET(sasrt_texture_scale_size_check);
  return on;
}
bool ResolveClearsBothOn_late_() {
  return UltLate(kUlt_ResolveClearsBothOn, REXCVAR_GET(banjo_renut_resolve_clears_both));
}
bool Fetch3DOn2DOnRead() {
  static const bool on = REXCVAR_GET(banjo_renut_fetch3d_on_2d);
  return on;
}
bool CullBothOn() {
  static const bool on = REXCVAR_GET(banjo_renut_cull_both);
  return on;
}
bool DepthBiasOn_late_() {
  return UltLate(kUlt_DepthBiasOn, REXCVAR_GET(rr6_depth_bias));
}
bool Deko3DDepthResolveLazyOn() {
  static const bool on = REXCVAR_GET(ultimate_deko3d_depth_resolve_lazy);
  return on;
}
bool Deko3DSunkClearsOn_late_() {  // port 1289
  return UltLate(kUlt_Deko3DSunkClearsOn, REXCVAR_GET(renut_deko3d_sunk_clears));
}
bool Deko3DSunkStencilOn() {  // port 1530
  static const bool on = REXCVAR_GET(renut_deko3d_sunk_stencil);
  return on;
}
bool Deko3DCoveredClearsOn() {  // port 1545
  static const bool on = REXCVAR_GET(renut_covered_clears) && REXCVAR_GET(renut_deko3d_sunk_clears);
  return on;
}
bool DrawIntoSwapImageOn() {  // port 1546
  static const bool on = REXCVAR_GET(renut_draw_into_swap_image);
  return on;
}
bool Deko3DDepthResolveOn() {
  static const bool on = REXCVAR_GET(sasrt_deko3d_depth_resolve);
  return on;
}
bool Deko3DCopyWaitOn_late_() {
  return UltLate(kUlt_Deko3DCopyWaitOn, REXCVAR_GET(sasrt_deko3d_copy_wait));
}
bool Deko3DClearNewOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_deko3d_clear_new);
  return on;
}
bool Deko3DVolumeAsArrayOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_deko3d_volume_as_array);
  return on;
}
bool VsKillAndOn() {
  static const bool on = REXCVAR_GET(banjo_deko3d_vs_kill_and);
  return on;
}
bool ExportOnlyDrawsOn_late_() {
  return UltLate(kUlt_ExportOnlyDrawsOn, REXCVAR_GET(banjo_renut_export_only_draws));
}
bool VertexFiniteOn() {
  static const bool on = REXCVAR_GET(banjo_renut_vertex_finite);
  return on;
}
// pgr4-nx (2026-12-07, the census for phase 7: Ryujinx's menus convert ~80 % of their dynamic vertex bytes through one
// layout whose every element swaps its 16-bit halves): ConvertVertices' one pass for a stream whose elements all swap
// their halves (render/vertex_format.cpp). In-run A/B target 487.
bool VertexHalvesOnePassKeyOn_late_() {
  return UltLate(kUlt_VertexHalvesOnePassKeyOn, REXCVAR_GET(renut_vertex_halves_one_pass));
}
bool EdramClearOverlapOn_late_() {
  return UltLate(kUlt_EdramClearOverlapOn, REXCVAR_GET(vivapinata_edram_clear_overlap));
}
bool DepthCoversColourOn_late_() {
  return UltLate(kUlt_DepthCoversColourOn, REXCVAR_GET(rr6_depth_covers_colour));
}
bool MissingInputW1On_late_() {
  return UltLate(kUlt_MissingInputW1On, REXCVAR_GET(keflings_renut_missing_input_w1));
}
bool Deko3DZeroStreamSlotOn() {
  static const bool on = REXCVAR_GET(ncaa14_deko3d_zero_stream_slot);
  return on;
}
bool LoopConstantsOn_slow_() {  // pgr4-nx (2026-12-09, the inlining pass): LoopConstantsOn inline in ultimate.h
  static const bool on = REXCVAR_GET(halo3_renut_loop_constants);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsLoopConstantsOn, on);
}
bool UserClipPlaneOn_slow_() {  // pgr4-nx (2026-12-09): the hot part in ultimate.h
  static const bool on = REXCVAR_GET(rr6_user_clip_plane);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsUserClipPlane, on);
}
bool XmaCacheGovernorOn() {
  static const bool on = REXCVAR_GET(blur_xma_cache_governor);
  return on;
}
bool IlomiloClipDisableOn_slow_() {  // pgr4-nx (2026-12-09, the inlining pass): the hot part in ultimate.h
  static const bool on = REXCVAR_GET(ilomilo_renut_clip_disable);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsIlomiloClipDisable, on);
}
bool IlomiloRectDepthClampOn_late_() {
  return UltLate(kUlt_IlomiloRectDepthClampOn, REXCVAR_GET(ilomilo_renut_rect_depth_clamp));
}
bool IlomiloGsNoClipOn() {
  static const bool on = REXCVAR_GET(ilomilo_renut_gs_no_clip);
  return on;
}
bool PointLeanGsOn() {  // port 1148
  static const bool on = REXCVAR_GET(renut_point_lean_gs);
  return on;
}
bool TextureSignsOn_late_() {
  return UltLate(kUlt_TextureSignsOn, REXCVAR_GET(sasrt_renut_texture_signs));
}
bool TextureExpAdjustOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_texture_exp_adjust);
  return on;
}
bool TextureIntFormatOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_texture_int_format);
  return on;
}
bool TextureIntExactOn() {
  static const bool on = REXCVAR_GET(renut_texture_int_exact);
  return on;
}
bool TargetGammaBiasOnRead() {
  static const bool on = REXCVAR_GET(halo3_renut_target_gamma_bias);
  return on;
}
bool TargetBiasRgbOn_late_() {  // blur-nx (2026-11-17)
  return UltLate(kUlt_TargetBiasRgbOn, REXCVAR_GET(halo3_renut_target_gamma_bias) && REXCVAR_GET(blur_renut_target_bias_rgb));
}
bool Fixed16FloatOn_late_() {
  return UltLate(kUlt_Fixed16FloatOn, REXCVAR_GET(sasrt_renut_fixed16_float));
}
bool Fixed16SnormOn_late_() {
  return UltLate(kUlt_Fixed16SnormOn, REXCVAR_GET(mua2_fixed16_snorm) && Fixed16FloatOn());
}
bool Fixed16Fp32On() {
  static const bool on = REXCVAR_GET(mua2_fixed16_fp32);
  return on && Fixed16FloatOn();
}
bool Fixed16ClampOn_late_() {
  return UltLate(kUlt_Fixed16ClampOn, REXCVAR_GET(sasrt_renut_fixed16_clamp) && Fixed16FloatOn());
}
bool DepthRestoreOn_late_() {
  return UltLate(kUlt_DepthRestoreOn, REXCVAR_GET(sasrt_renut_depth_restore));
}
bool ReverseDepthRemapOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_reverse_depth_remap);
  return on;
}
int SplitFrameMb() {
  static const int mb = REXCVAR_GET(banjo_renut_split_frame_mb);
  return mb;
}
bool TextureKeepOnSignsOn_late_() {
  return UltLate(kUlt_TextureKeepOnSignsOn, REXCVAR_GET(sasrt_renut_texture_keep_on_signs) && TextureSignsOn());
}
bool ConstantF4PendingOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_constant_f4_pending);
  return on;
}
bool ResolveReadbackOn_late_() {
  return UltLate(kUlt_ResolveReadbackOn, REXCVAR_GET(sasrt_renut_resolve_readback));
}
bool ExportsHeldOn_late_() {
  return UltLate(kUlt_ExportsHeldOn, REXCVAR_GET(sasrt_renut_exports_held));
}
bool TextureFetchOnlyOn_late_() {
  return UltLate(kUlt_TextureFetchOnlyOn, REXCVAR_GET(sasrt_renut_texture_fetch_only));
}
bool TextureMemoFetchOnlyOn_late_() {
  return UltLate(kUlt_TextureMemoFetchOnlyOn, REXCVAR_GET(sasrt_renut_texture_memo_fetch_only) && TextureFetchOnlyOn());
}
bool TextureMemoFetchOnlyVerifyOn() {
  static const bool on = REXCVAR_GET(sasrt_renut_texture_memo_fetch_only_verify) && TextureMemoFetchOnlyOn();
  return on;
}
bool ReplayInheritSameOn() {
  static const bool on = REXCVAR_GET(ultimate_renut_replay_inherit_same);
  return on;
}
bool HeldExportsGuardOn() {
  static const bool on = REXCVAR_GET(ultimate_renut_held_exports_guard);
  return on;
}
bool PlainFetchesOn() {
  return sasrt::gpu_round::On(sasrt::gpu_round::kPlainFetches);  // sasrt_gpu_plain_fetches, the GPU round's item 2
}
bool RecordsLockFreeOn_late_() {
  return UltLate(kUlt_RecordsLockFreeOn, REXCVAR_GET(rr6_records_lockfree));
}
bool Format10BitExactOn() {
  static const bool on = REXCVAR_GET(renut_format_10bit_exact);
  return on;
}
bool FormatEdramAsVariantsOn() {
  static const bool on = REXCVAR_GET(renut_format_edram_as_variants);
  return on;
}
bool Format7e3Rg11b10On() {
  static const bool on = REXCVAR_GET(renut_format_7e3_rg11b10);
  return on;
}
bool DepthFloatNoStencilOn() {
  static const bool on = REXCVAR_GET(renut_depth_float_no_stencil);
  return on;
}
bool Float32PointFilterOn_late_() {
  return UltLate(kUlt_Float32PointFilterOn, REXCVAR_GET(renut_float32_point_filter));
}
bool DiagFormatsOn_late_() {
  return UltLate(kUlt_DiagFormatsOn, REXCVAR_GET(renut_diag_formats));
}
bool ZeroLevelRecheckOn() {
  static const bool on = REXCVAR_GET(dishonored_renut_zero_level_recheck);
  return on;
}
bool VertexReadableCheckOn() {
  static const bool on = REXCVAR_GET(dishonored_renut_vertex_readable_check);
  return on;
}
bool Clamp7e3On_slow_() {  // pgr4-nx (2026-12-09, the inlining pass): the hot part in ultimate.h
  static const bool on = REXCVAR_GET(dishonored_renut_clamp_7e3);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsClamp7e3, on);
}
bool DmcWideAlphaOnRead() {  // dmc_devil-nx: only with the bias on the colour too (constant 927 is pushed only then)
  static const bool on = REXCVAR_GET(dmc_renut_target_wide_alpha) && TargetBiasRgbOn();
  return on;
}

// pgr4-nx (2026-12-05): ultimate.h's inline switches, latched once.
constinit UltLatched g_ult;
// Port 960 (renut-ultimate, 2026-12-19; Table Tennis's console finding): the Switch exception handler commits guest
// physical memory on its first touch inside the guest window too (sdk/src/core/commit_first_touch_rule.h): before it,
// such a touch was fatal on the console (Table Tennis 4 s in, a stray read through the heap's 0xCD fill). The
// handler's switch is on from the start; this key can only turn it off, from the render thread's start.
REXCVAR_DEFINE_BOOL(switch_commit_on_first_touch, true, "Kernel",
                    "Switch: the first touch of guest physical memory not committed yet commits it (a 4 MB chunk) and "
                    "retries, inside the guest window too, as xmemory.cpp meant. false: such a touch is fatal, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if defined(__SWITCH__)
extern "C" uint32_t g_rex_commit_first_touch;  // sdk/src/core/exception_handler_switch.cpp
#endif
void LatchUltimateSwitches() {
#if defined(__SWITCH__)
  g_rex_commit_first_touch = REXCVAR_GET(switch_commit_on_first_touch) ? 1u : 0u;  // port 960
#endif
  g_ult.const_nan_flush = ConstNanFlushOnRead();
  g_ult.texture_scale_size_check = TextureScaleSizeCheckOnRead();
  g_ult.fetch3d_on_2d = Fetch3DOn2DOnRead();
  g_ult.target_gamma_bias = TargetGammaBiasOnRead();
  g_ult.dmc_wide_alpha = DmcWideAlphaOnRead();
}
}  // namespace banjo::renut_gpu
