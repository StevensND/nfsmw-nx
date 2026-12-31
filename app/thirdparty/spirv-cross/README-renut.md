# SPIRV-Cross (GLSL back end)

Khronos Group's SPIRV-Cross, https://github.com/KhronosGroup/SPIRV-Cross, commit
22b22f5685d868828be01c9ac00c31902e60afd9 (2025-05-08), the files of its core and GLSL back end, with base port 1496's
changes for its one use here (marked `port 1496`, `SPIRV_CROSS_ONCE` or `SPIRV_CROSS_COMPUTE_450`):

- `StringStream`'s functions are not inlined, and `join()` and `statement()` hand a list of pieces to one writer.
- `SPIRV_CROSS_COMPUTE_450` (`spirv_common.hpp`, 1 unless given): the options, the back end's traits and the stage are
  constants, for compute shaders in desktop GLSL 450. `compile()` throws for another stage. **Build with
  `-DSPIRV_CROSS_COMPUTE_450=0` for anything else** (a PC tool, other stages, OpenGL ES, Vulkan's GLSL).
- Port 1924 (marked so), under the same switch: what `compile()` cannot reach there, or what the shader compiler behind it (uam)
  has never taken, is out: flattened buffers and interface blocks, buffer references, a compute shader's outputs, ray tracing,
  Qualcomm's image operations, AMD's fragment masks, cooperative matrices. Their operations are named in the error instead
  of being written as GLSL. Subgroup operations stay: uam takes them, and a Lossless.dll may bring its author's own SPIR-V.

Tests: `tools/tests/spirv_cross_text_test.py`, `tools/tests/spirv_cross_compute_test.py`. `tools/deko3d_build_tools.sh` builds
the PC tool from a checkout of its own, not from here. Apache-2.0 (`LICENSE`) or MIT (`LICENSE-MIT.txt`).

Used on the Switch only, by `app/src/renut_engine/gpu/backend/lsfg_translate.cpp` (base port 1120: LSFG's shader cache made
on the console from the player's own Lossless.dll). The CMake option `BANJO_LSFG_PREPARE` leaves it out.
