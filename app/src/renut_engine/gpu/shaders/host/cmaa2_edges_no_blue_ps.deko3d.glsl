#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=1
// Port 2063 (CMAA2; renut_cmaa2_edges_without_blue, off): the edges by red and green alone, a third fewer reads. NOT Intel's picture: other edges here and there.
#define FOUR(x, y) (textureGatherOffset(t_colour, at, ivec2(x, y), 1) * 0.66 + textureGatherOffset(t_colour, at, ivec2(x, y), 0) * 0.34)
//#include "cmaa2_common.glsli"
//#include "cmaa2_edges.glsli"
