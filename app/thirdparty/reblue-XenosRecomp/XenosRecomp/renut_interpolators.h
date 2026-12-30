// Port 576 (pgr4-nx, 2026-12-04; its 0002 and 0003): the interpolator switches that both XenosRecomp
// (shader_recompiler.cpp's INTERPOLATORS) and the host geometry shaders (app/src/renut_engine/gpu/shaders/host
// rectangle_list_gs.hlsl, point_sprite_gs.hlsl) must agree on: SPIR-V matches the stages by location, so a game
// shader's interpolator the geometry shaders do not pass leaves every later one a register short (pgr4-nx: every
// rectangle-list pipeline failed on D3D12). Only defines: read by C++ and HLSL alike.
#ifndef RENUT_INTERPOLATORS_H
#define RENUT_INTERPOLATORS_H

// Port 1148: the locations of two of them, for the lean point-sprite geometry shaders (point_sprite_gs.hlsl, RENUT_GS_LEAN) and
// the test that a pixel shader reads no others (render/pipeline.cpp): 16 TEXCOORD, 2 COLOR, 3 NORMAL, TANGENT0, BINORMAL0, then
// FOG0, POSITION2, the switches' ones and the point coordinate. tools/tests/point_lean_gs_test.py counts them again.
#define RENUT_LOCATION_FOG0 23
#define RENUT_LOCATION_POINTCOORD \
    (25 + RENUT_INTERPOLATOR_POSITION1 + RENUT_INTERPOLATOR_TANGENT1 + 3 * RENUT_INTERPOLATOR_COLOR2_4)

// TANGENT1 (Project Gotham Racing 4's shaders pass a vector through it: vertex shaders write oTangent1, pixel shaders
// read iTangent1). Last, so every interpolator before it keeps its location. A port switch, OFF by default: on, every
// game shader and the geometry shaders get one more interpolator (another shader interface: every shader package and
// DKSH cache made again).
#ifndef RENUT_INTERPOLATOR_TANGENT1
#define RENUT_INTERPOLATOR_TANGENT1 0
#endif

// Port 609 (kanelynch-nx, 2026-12-05): COLOR2, COLOR3 and COLOR4 (one of Kane & Lynch's vertex shaders writes oColor2-4
// and its pixel shader reads iColor2-4: the PC build's DXC errors, "use of undeclared identifier"). After TANGENT1, last,
// so every interpolator before them keeps its location; the geometry shaders pass them on (an array at COLOR2). A port
// switch, OFF by default: on, every game shader and the geometry shaders get three more interpolators (every shader
// package and DKSH cache made again).
#ifndef RENUT_INTERPOLATOR_COLOR2_4
#define RENUT_INTERPOLATOR_COLOR2_4 0
#endif

// Port 382's POSITION1 (ssasr-nx: 22 of its vertex shaders write oPosition1, 286 pixel shaders read iPosition1), here since
// port 1108 (gracemeria-nx, 2026-12-26): the geometry shaders pass it on too, so a game with it can draw rectangle lists and
// point sprites. After POSITION2 and before TANGENT1. A port switch, OFF by default, as the two above. (0 or 1: a port that
// had it as an empty #define gives it a 1.)
#ifndef RENUT_INTERPOLATOR_POSITION1
#define RENUT_INTERPOLATOR_POSITION1 0
#endif

#endif  // RENUT_INTERPOLATORS_H
