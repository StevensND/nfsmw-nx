# uam in SwitchWakerHD

uam 1.1.0, https://github.com/devkitPro/uam at `5a5afc2` (LICENSE: zlib for uam's own files, MIT for
mesa-imported/). Built by `CMakeLists.txt` (no meson) as the static library `uamlib`; the renderer uses
it through `uam_api.h` (init / compile, one thread only). `generated/` holds what meson would produce
with bison, flex and mako: rerun `tools/generate.sh` (bison, flex, python3-mako; e.g. the `uam-host`
Docker image) after editing a `.yy`, `.ll`, `.y`, `.l` or `ir_expression_operation.py`.

Every change to upstream files is marked `SwitchWakerHD patch N`.

1. **Real mutexes** (`mesa-imported/c11/threads.h`). Upstream's header is a single-threaded stub; it
   now maps to pthread mutexes. uam is still NOT reentrant (static `gl_context` in
   `source/glsl_frontend.cpp`; three threads crash even with these mutexes): compile on one thread.
2. **DKSH in memory**: `DekoCompiler::WriteDksh(std::vector<uint8_t>&)` next to `OutputDksh`, same
   bytes without a file (`source/compiler_iface.*`).
3. **Log callback** (`source/uam_log.h`, `source/mini-os.c`): the frontend's and the compiler
   interface's `fprintf(stderr)`, Mesa's `_mesa_warning` / out-of-memory messages, `os_log_message`
   and nv50_ir's `ERROR` (a no-op in release builds before) go to `uam_set_log_callback` (stderr
   when unset). `uam::compile` collects them in `Result::log`.
4. **No exit/abort from CompileGlsl**: the `exit(1)` in `st_glsl_to_tgsi.cpp`, the `abort` in
   `lower_mat_op_to_vec.cpp` and `nv50_ir_from_tgsi.cpp`, nv50_ir's `FATAL` and flex's
   `YY_FATAL_ERROR` (both lexers) call `uam_fatal`, which logs and `longjmp`s back to
   `DekoCompiler::CompileGlsl`; the compile returns false and what it had allocated is leaked.
   Mesa's `assert`/`unreachable` stay compiled out (`NDEBUG` is always defined for `uamlib`); the
   `abort`s in `ir_validate.cpp` exist only in `DEBUG` builds.
5. **Resident frontend** (`DekoCompiler::SetFrontendResident`, `uam::init(true)`): Mesa's built-in
   GLSL function library and type tables are built on the first compile and kept, instead of being
   rebuilt and freed around every `DekoCompiler` as the uam tool does. Same bytes; about 20 % less
   compile time on the host.
6. **Deterministic scheduling data** (`mesa-imported/codegen/nv50_ir.cpp`, `Instruction::init`):
   `sched` starts at 0x7e0. `SchedDataCalculatorGM107::setDelay` reads the wait mask of the next
   block's first instruction before that block is visited, i.e. uninitialised heap memory (valgrind:
   "Conditional jump or move depends on uninitialised value(s)" in `setDelay`). Upstream uam's stall
   counts therefore depend on what the heap held: compiled in one process after other shaders, 89 of
   the prototype's 1561 Cemu shaders came out different from the uam tool's files, and a fresh run of
   the prototype's own uam binary no longer reproduces 5 of the reference files it wrote. 0x7e0 (no
   barrier, nothing to wait on) is what the scheduler gives every instruction before it runs.

7. **No dual issue** (`mesa-imported/codegen/nv50_ir_emit_gm107.cpp`, `SchedDataCalculatorGM107::setDelay`):
   uam's Maxwell dual-issue scheduling (README: "enhanced with new experimental findings"; Mesa 20.1,
   which gfx/gl runs on, never dual-issues) made 4x8-pixel blocks (one 32-thread fragment warp) of
   sunlit surfaces flicker with wrong lighting on Outset and in Dragon Roost Cavern. Bisected on the
   console (2026-10-07) with the renderer's load-time patch of the scheduling words: as compiled =
   specks, no dual issue = clean, same fps. Every instruction now gets its normal stall count instead
   of a zero-delay pair.

8. **Stall 2 before a new block** (`mesa-imported/codegen/nv50_ir_emit_gm107.cpp`,
   `SchedDataCalculatorGM107::setDelay`; found in SwitchWaker, its patch 8, devkitPro/uam#7): Mesa
   20.1's rule restored. A dependency barrier becomes active one clock after the instruction that
   sets it, so Mesa gives an instruction that sets one stall 2 when the next instruction is in another
   block (whose waits are not known yet). uam asked the next block's entry instead, and that entry's
   "wait on every barrier" is only added when the block is visited: the last instruction of a block
   got stall 1 and the next block's first one could pass the barrier before it was active. On
   SwitchWaker's console (2026-10-08) the light volumes' fragment epilogue `MOV R0, 1.0` overwrote
   `IPA.SAT R3 = a[0x8c] * R0` (R0 = 1/w) before the IPA read it: flickering 4x8-pixel specks on every
   torch halo. Not seen here yet (latent: same uam, same pattern possible in any shader whose block
   ends on a barrier-setting instruction). The DKSH compiler name gains "patch 8", so every cached
   DKSH is rebuilt.

9. **Chained-MUL post-factor** (lp3-nx's uam patch 9, 2026-11-27; base port 521;
   `mesa-imported/codegen/nv50_ir_peephole.cpp`, `ConstantFolding::tryCollapseChainedMULs`): for
   `r = x * 2^k; t = r * y; u = t * 2^m` the first fold gave `t = x * y` with post-factor k, and the
   second then set the post-factor to m, overwriting k: one power of two lost (Lost Planet 3's
   depth-of-field downsample PS 3A34F86A69F1CAB5 came out 4x too bright; `x * 8 * y * 8` came out
   x * y * 8). Both folds now check the combined exponent (the instruction's own post-factor is part
   of `f`); out of +-3 there is no fold and the separate multiply stays. The DKSH cache tag becomes
   `uam110-sw8-bnx5` (banjo_renut_deko3d.cpp kCacheTag). Test: `tools/tests/uam_chained_mul_test.py
   <uam.exe>` compiles four shaders and adds up the decoded FMUL post-factors and power-of-two
   immediates (`--expect-bug` checks that an unpatched uam fails them).

10. **An inverted zero test of a SET_AND / SET_OR / SET_XOR** (wwe2k14-nx's 67cdf629, 2026-11-06; base port 535;
   `mesa-imported/codegen/nv50_ir_peephole.cpp`, `ConstantFolding::opnd`, `case OP_SET`): `set cc (set_and a, b, p), 0`
   was folded into the inner instruction by inverting its compare only, keeping the AND with p: `!(a && p)` became
   `(!a && p)` (it is `!a || !p`), and `bool >= 0` became `a && p` (it is always true). WWE 2K14's font vertex shader
   (D4FEAC17) computed `!(0 < c4 && c4 <= 0.5)` as `c4 > 0.5`, so with c4 = 0 it set the pixel shader's colour-fill
   flag and every line of text drew as solid white blocks (1 of its 677 shaders compiled differently; 0 of the
   installer's 195 Katamari test shaders). An origin other than a plain SET now folds only for the tests that keep its
   result (`> 0`, `!= 0`). The DKSH cache tag becomes `uam110-sw8-bnx6`. Test: `tools/tests/uam_set_and_fold_test.py
   <uam.exe>` compiles an AND and an OR form and reads the final IR (`UAM_IR_DEBUG=1`): the combining SET must keep the
   source's compare (`--expect-bug` checks that an unpatched uam inverts it).

11. **Three exact passes** (pgr3-nx's shader round, 2026-12-03; base port 539; `mesa-imported/codegen/nv50_ir_peephole.cpp`,
   before the final DeadCodeElim at level >= 2, each with a banjo flag that turns it off; the default flags stay 1471):
   SelectArms (off: 33554432; selects of selects, and values used only under a select's own condition, take the arm
   directly; functions with back edges are skipped), constant selects (off: 67108864; a select whose condition is an
   immediate or a mov'd immediate becomes its operand), early discards (off: 134217728; the alpha test's predicated
   discard moved up to just after its predicate). PGR3: -1.8 % / -0.5 % and -0.75 % / -0.65 % pixel / vertex
   instructions. The DKSH cache tag is unchanged (exact: a cache compiled before holds equivalent code); the keys
   `banjo_deko3d_uam_select_arms`, `banjo_deko3d_uam_const_selects`, `banjo_deko3d_uam_early_discards` (on) set the flags.
   Checked with tools/nvir_equiv.py (flags on against off).
12. **32 vertex inputs** (vivapinata-nx, 2026-12-04; `mesa-imported/main/config.h`, `mesa-imported/compiler/shader_enums.h`
   and `.c`, `source/glsl_frontend.cpp`, `source/tgsi_support.cpp`): `MAX_VERTEX_GENERIC_ATTRIBS` 32 (was 16;
   `VERT_ATTRIB_GENERIC16..31` added, `VERT_ATTRIB_MAX` 48, inside the 64-bit `inputs_read`), the vertex stage's
   `MaxAttribs` 32, and `index_to_input` one longer for the edge flag set up after a 32nd input. Maxwell has 32 generic
   attributes and uam already mapped location n to `NvAttrib_Generic(n)` and the header's `imap_generic_vector` (32);
   Mesa's GLSL front end stopped at 16. Viva Pinata's 12 morph-target vertex shaders read 17 or 18 inputs (nine
   positions, normal, tangent, binormal, texcoords, colour); tools/deko3d_glsl.py now takes up to 32. Exact for what
   compiled before: all 1,357 of Viva's vertex shaders and every eighth pixel shader (236) give the same DKSH bytes with
   and without the patch. The DKSH cache tag is unchanged (no shader that compiled before changes). The `VERT_BIT_*`
   macros (32-bit `BITFIELD_BIT`) are wrong past bit 31 now; nothing uam builds uses them.
   Base port 551 (2026-12-04): the same, checked on the base's copy (the `VERT_BIT_*` macros are only defined; the
   other uses of `VERT_ATTRIB_MAX` size arrays); `RENUT_UAM_VERTEX_INPUTS=16` makes tools/deko3d_glsl.py refuse
   17 or more again (a package for an unpatched uam), and plume binds at most its 32 `attribs` whatever the vin map
   says. tools/tests/uam_vertex_inputs_test.py.
13. **No dual-issue pairing on Maxwell, on request** (fnv-nx, 2026-12-06; base port 567;
   `mesa-imported/codegen/nv50_ir_peephole.cpp` `Program::optimizePostRA`): banjo flag 268435456 skips `PostRADualIssue`
   for GM107 and later. The emitter never dual-issues (patch 7), so the pairs it makes are not used, and FNV-NX found its
   search still stalling on Fallout: New Vegas's largest pixel shaders after port 162. The pass also reorders (an
   independent instruction moved between two others), so the flag changes the code's order, not its result: OFF by
   default (key `banjo_deko3d_uam_dual_issue_pass`, true), its own DKSH cache file when set.

14. **Every float multiply in the Xenos' rule** (base port 612, 2026-12-09, from f3-nx's shader multiply;
   `mesa-imported/codegen/nv50_ir_from_tgsi.cpp` `Source::scanSource`, `nv50_ir_peephole.cpp`
   `AlgebraicOpt::tryADDToMADOrSAD`, `nv50_ir_emit_gm107.cpp` `emitFMZ`): the Xenos multiplies as Shader Model 3 does, 0
   times anything is 0 (infinity and NaN too). Gallium Nine's TGSI_PROPERTY_MUL_ZERO_WINS path was already here: with
   `mul_zero_wins` every f32 MUL, MAD, FMA, DP2-4, LRP and DST gets `dnz`, which Maxwell's FMUL and FFMA carry as their
   FMZ mode at no cost. It is now set for every shader unless banjo flag 536870912 asks for IEEE products (key
   `renut_deko3d_uam_mul_zero_wins`, true), and XenosRecomp writes plain products for deko3d (F3NX's compare and select a
   product grew Katamari's GLSL package 8.2 % and its compiled code 6.4 %: 4,957,440 -> 5,272,320 DKSH bytes; with this,
   4,957,440 both ways, 188 of 195 shaders differing only in FMZ bits). Two fixes with it: a dnz MUL now fuses with its
   ADD into a MAD on GM107 and later (the old guard is for chips whose MAD has no such mode; without it a shader could
   have more instructions than with IEEE products), the MAD dropping the ADD's ftz; and `emitFMZ` writes FMZ (2) when
   dnz is set, not dnz << 1 | ftz (3 is no mode of the field). The DKSH cache tag becomes `uam110-sw8-bnx7`: the deko3d
   GLSL is the same text as before, so a cache compiled with IEEE products would otherwise still be loaded. Test:
   `tools/tests/uam_mul_zero_wins_test.py <uam.exe>` compiles five shaders both ways and reads the final IR
   (`UAM_IR_DEBUG=1`): every product dnz by default, none with the flag, the same instruction count, other DKSH bytes.

15. **Packed half precision** (pgr4-nx, 2026-12-11; marked
   `pgr4-nx patch 1`; 15 because the base's 12-14 (its ports 551, 567, 612) come with the next base sync): the GLSL built-in `uint dk_h2op(uint ctl, uint a, uint b, uint c)`, one Maxwell sm_53 HADD2 /
   HMUL2 / HFMA2 / HSET2 on two halves packed in a uint (x in the low 16 bits). `ctl` must be a constant: bits 0-1 the
   kind (0 HADD2, 1 HMUL2, 2 HFMA2, 3 HSET2), 2-3 / 4-5 the swizzles of a / b (0 both halves, 1 an f32 broadcast to both
   lanes, 2 x x, 3 y y), 6 / 7 negate a / b (HMUL2, HFMA2: either negates the product), 8 / 9 abs a / b (not HFMA2),
   10-11 c's swizzle and 12 negate c (HFMA2) or 10-13 the compare (HSET2: 1 LT, 2 EQ, 3 LE, 4 GT, 5 NE, 6 GE, 9-14 the
   unordered ones), 14 the f32 output (lane x as a float; HSET2: 1.0 instead of a 0xffff mask), 16 saturate, 17 FTZ
   (HADD2, HSET2) or FMZ mode 1 (HMUL2, HFMA2), 18 FMZ mode 2. The path: `glsl/builtin_functions.cpp` (an intrinsic,
   `ir_intrinsic_dk_h2op` in `glsl/ir.h`), `state_tracker/st_glsl_to_tgsi.cpp` (TGSI_OPCODE_H2OP, 250:
   `pipe/p_shader_tokens.h`, `tgsi/tgsi_info_opcodes.h`, `tgsi/tgsi_info.c`), `codegen/nv50_ir_from_tgsi.cpp` (OP_H2,
   ctl into subOp / saturate / ftz / dnz; a ctl that is not an immediate fails the compile), `codegen/nv50_ir.h`,
   `nv50_ir_print.cpp`, `nv50_ir_target.cpp` (ARITH, three sources), `nv50_ir_target_gm107.cpp` (the fixed latency of
   FFMA, 6) and `codegen/nv50_ir_emit_gm107.cpp` (`emitH2`: the register forms 0x5d10 / 0x5d08 / 0x5d00 / 0x5d18, the
   fields from Ryujinx's decoder, Ryujinx.Graphics.Shader/Decoders/InstDecoders.cs). Only GPR operands (a constant is a
   MOV32I; immediate 0 is RZ). A shader without dk_h2op compiles as before: the 51 host shaders' DKSH were byte-identical
   before and after. Used by `shaders/host/fsr_easu_ps.deko3d.glsl` (FSR 1's taps, two an instruction).
   PACK (ctl 0x8000 alone): (a, b), two f32 bit patterns, as a pair of halves. `codegen/nv50_ir_lowering_gm107.cpp`
   (`GM107LegalizeSSA::handleH2Packs`, at the SSA stage): the packs of a bound 2D gather's components 0 1 (and 2 3), when
   they are all its results' uses, make it a TLD4S.F16 (`tex.f16` in `codegen/nv50_ir.h`; bit 55 in `emitTEXS`; its two
   defs single registers in `nv50_ir_ra.cpp`'s `texConstraintGM107`), the others an HMUL2 (a * (1, 0)) and an HFMA2
   (b * (0, 1) + that). The 51 host shaders' DKSH stayed byte-identical.

Check: `uam_dksh_test` (`-DWWHD_UAM_TEST=ON`) compiles a directory of GLSL files in one process and
compares the DKSH bytes with reference files written by the `uam` tool (target `uam_tool`), one
process per shader.

16. **The vertex fetch's address and conversions** (pgr3-nx, 2026-12-15; `mesa-imported/codegen/nv50_ir_peephole.cpp`, two
   exact passes, each with a banjo flag that turns it off; the default flags stay 1471):
   - `GlobalOffsetFold::stripConstant` (off: 1073741824): the bound vertex fetch's word address is
     `((base + (index * stride + offset) * 4 + k) + window) & ~3`, so GlobalOffsetFold (which reads only `x + k` and
     `(x + k) << s`) left a sum, a mask and a 64-bit add for every word. The constant is now taken out of nested sums,
     SHL and SHLADD, and through a mask of the low bits it does not touch ((r + k) & ~(2^n - 1) is (r & ~(2^n - 1)) + k
     for a k that is a multiple of 2^n): the words of one element share one address, each load with its own offset.
   - `ConversionFold` (off: 2147483648), after PermuteOpt: a conversion from a half reads its half itself (CVT F16 / S16 /
     U16's selector for an AND 0xffff, SHR 16 or EXTBF before it), SHL + SHR of a field as one signed EXTBF, no mask of
     bits a shift left zero already, TRUNC + CVT as one CVT towards zero.
   PGR3: the crowd's vertex shader 305 to 234 instructions, the cars' 341 to 241 and 681 to 585; no pixel shader changes.
   - the same flag, after SelectArms: `ConversionFold::maskSelect`, a select between a value and 0 by a compare's 0 / ~0 mask
     is AND(value, mask) or AND(value, ~mask): the logic unit's one clock instead of the two a select, a shift and an FMNMX share.
   Key `pgr3_deko3d_uam_fetch_folds` (on) sets both. The DKSH cache tag is unchanged (exact), but a cache compiled before
   holds the longer code: rebuild it. Checked with tools/nvir_equiv.py, flags on against off, over a race's 223 variants.

17. **dFdy** (pgr3-nx, 2026-12-15; `mesa-imported/state_tracker/st_glsl_to_tgsi.cpp`, `ir_unop_dFdy`): Mesa multiplies dFdy's
   operand by STATE_FB_WPOS_Y_TRANSFORM's sign, a state uam never backs: the shader read word 0 of constant buffer 0 (deko3d's
   gl_BaseVertex, 0), so every vertical derivative was 0 (sasrt-nx's finding of 2026-12-03, base port 519). The multiply is
   gone: the hardware's derivative, the row below minus the row above, HLSL's ddy. Only a shader with dFdy changes: none of
   PGR3's or Katamari's game shaders has one (a game whose shaders use the Xenos's getGradients gets its vertical gradient
   back; its DKSH cache must be rebuilt). Used by smaa_edge_quad_rows_ps (three samples a pixel instead of four).

18. **Instruction order** (pgr3-nx, 2026-12-15; `mesa-imported/codegen/nv50_ir_peephole.cpp`, `PostRASchedule`; off: flag 16777216,
   key `pgr3_deko3d_uam_schedule`, on): after register allocation each straight stretch is put in a new order by a list scheduler:
   the instruction whose results are waited for longest goes first, so loads, interpolations and texture fetches start early and
   the arithmetic between them fills their wait. Only the order changes, never an instruction or a register: every read after write,
   write after read and write after write of a register, predicate or flag keeps its order, and memory, discard, barrier and export
   operations keep theirs among themselves. The latencies it plans with (4 arithmetic, 4 through the compare unit, 10 for the
   conversion / interpolation units, 100 a texture, 80 a load) are the best of about 25 settings on the console.
   PGR3's 24 heaviest pixel shaders, weighted by their place in a frame: -3.6 to -4 % on the console; the whole frame 27.6 to 26.3 ms.
   Checked: `UAM_SCHED_CHECK` (the PC tool) compares both orders' dependences: 313 shaders, 36,367 stretches, none wrong; and the 24
   shaders' pictures on the console, six inputs, both forms: no bit differs.

19. **Packed halves from samples and texel loads** (renut-ultimate, 2026-12-18, for MAKO
   Scaler's taps; `mesa-imported/codegen/nv50_ir_lowering_gm107.cpp`, `nv50_ir_emit_gm107.cpp`, `nv50_ir_ra.cpp`): patch 15's
   fusion for bound 2D samples and texel loads too. The PACKs of a bound 2D `textureLod` / `texture` (TEXS) or `texelFetch`
   (TLDS) result's components 0 1 (and 2 3), when they are all its uses, make it a TEXS.F16 / TLDS.F16: the first register
   gets components 0 1 as halves, the second 2 3 (opcodes 1101000 and 1101001, bit 59 clear where the f32 forms 1101100 and
   1101101 have it set; the layout as Ryujinx's TexsF16 / TldsF16 decode and write it, InstTable.cs and InstEmitTexture.cs
   EmitTexs). 2D and RECT targets only, no shadow, no indirect handle; TEXS without offsets, TLDS with at most AOFFI (the short
   forms' own rules); the f32 form's sources (handleScalarTexGM107's, whose 2D-array TLDS case never qualifies). Off with
   `UAM_BANJO_FLAGS2` bit 2 (nv50_ir_get_banjo_flags2). Only a shader that PACKs such a result changes: the 60 host shaders'
   DKSH were byte-identical before and after (the scratchpad's uam_same.py). MAKO's FP16 form
   (`shaders/host/ui_upscale_mako_fp16_ps.deko3d.glsl`): 356 instructions to 292 (48 registers), eight TEXS.F16.

PC-only test switches of the tool (environment; never read on the console): `UAM_SCHED` (the latencies), `UAM_SCHED_CHECK`,
`UAM_DUAL_ISSUE` (pairs of instructions: 0.5 % on the console and wrong pixels in 7 of 24 shaders: keep it off) and
`UAM_NO_CUBE_NORM` (a cube map coordinate not normalised: 77 million pixels differ: the hardware needs it).
