#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=1
// Port 2063 (CMAA2): the edges by Intel's brightness (its RGBToLumaForEdges, of the colours as they are stored).
#define FOUR(x, y) (textureGatherOffset(t_colour, at, ivec2(x, y), 1) * 0.587 + textureGatherOffset(t_colour, at, ivec2(x, y), 0) * 0.299 + textureGatherOffset(t_colour, at, ivec2(x, y), 2) * 0.114)
//#include "cmaa2_common.glsli"
//#include "cmaa2_edges.glsli"
