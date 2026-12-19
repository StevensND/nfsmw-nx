// Port 576 (pgr4-nx, 2026-12-04; its 0002 and 0003): the interpolator switches that both XenosRecomp
// (shader_recompiler.cpp's INTERPOLATORS) and the host geometry shaders (app/src/renut_engine/gpu/shaders/host
// rectangle_list_gs.hlsl, point_sprite_gs.hlsl) must agree on: SPIR-V matches the stages by location, so a game
// shader's interpolator the geometry shaders do not pass leaves every later one a register short (pgr4-nx: every
// rectangle-list pipeline failed on D3D12). Only defines: read by C++ and HLSL alike.
#ifndef RENUT_INTERPOLATORS_H
#define RENUT_INTERPOLATORS_H

// TANGENT1 (Project Gotham Racing 4's shaders pass a vector through it: vertex shaders write oTangent1, pixel shaders
// read iTangent1). Last, so every interpolator before it keeps its location. A port switch, OFF by default: on, every
// game shader and the geometry shaders get one more interpolator (another shader interface: every shader package and
// DKSH cache made again). Not with RENUT_INTERPOLATOR_POSITION1, which the geometry shaders do not pass.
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

#endif  // RENUT_INTERPOLATORS_H
