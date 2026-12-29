// Port 1148 (gracemeria-nx, 2026-12-26; renut_point_lean_gs): point_sprite_lean_gs.hlsl without the clip distance (see
// point_sprite_noclip_gs.hlsl).
#define RENUT_GS_LEAN 1
#define RENUT_GS_NO_CLIP 1
#include "point_sprite_gs.hlsl"
