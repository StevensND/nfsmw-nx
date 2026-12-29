#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=1
// Port 1971 (TAA of a scene laid over another): which tiles of 16 x 16 pixels the scene has drawn in, or within two pixels of (its depth is not what it was
// cleared to). One, for the pixel around a scene that is smoothed with it; and one more, for the next frame reads this one's history between two pixels: a
// tile that is left out is empty then, and nothing of it may be read where the scene is.
// A pixel of this pass is four of the picture, with one read: neighbours read neighbours, and no read waits for another. (A pixel a tile, with its hundred
// reads one behind the other, took 0.3 ms on the console, more than it saved.) What is found goes into a buffer, a word a tile: this pass's number, so
// nothing needs clearing. A tile too many costs its pixels and changes none.
//#include "taa_common.glsli"
layout(binding = 0) uniform sampler2D t_depth;  // point
layout(binding = 12, std430) writeonly buffer TaaTiles { uint tile[]; };
void main()
{
    vec2 corner = gl_FragCoord.xy * 2.0;  // the four's own, in the picture's pixels
    vec4 d = textureGather(t_depth, corner * lr.zw);
    if (d.x != jit.z || d.y != jit.z || d.z != jit.z || d.w != jit.z)
    {
        // the tiles of the first and the last pixel around
        ivec2 last = ivec2(til.z & 0xFFFFu, til.z >> 16) - 1, at = ivec2(corner);
        ivec2 a = clamp(((at - 3) >> 4) - ivec2(til.xy), ivec2(0), last), b = clamp(((at + 2) >> 4) - ivec2(til.xy), ivec2(0), last);
        int wide = last.x + 1;
        tile[a.y * wide + a.x] = til.w;
        if (a != b)
        {
            tile[a.y * wide + b.x] = til.w;
            tile[b.y * wide + a.x] = til.w;
            tile[b.y * wide + b.x] = til.w;
        }
    }
}
