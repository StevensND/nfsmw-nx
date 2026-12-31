// Port 1263 (MPayne3-nx, maafeu, 2026-12-26; its stencil_classes_cs.hlsl; renut_restore_stencil_adaptive): one word about the
// stencil bytes the EDRAM depth restore is about to write (render/draw.cpp, RestoreStencilSummaryLocked). For each colour
// texel it reads (depth_restore_ps.hlsl's: the same half-tile swap, the same rounding; the restore's translate is 0) the
// stencil is the word's low byte and the depth its other 24 bits:
//   bits  0- 7: the OR of the stencil bytes of the texels whose depth bits are 0
//   bits  8-15: the OR of their complements
//   bits 16-23: the OR of the stencil bytes of the other texels
//   bits 24-31: the OR of their complements
// The word is copied into the texel restore_select_vs.hlsl reads. Each thread takes 2 x 2 pixels; the group ORs its threads'
// bits in shared memory and one thread ORs the group's into the buffer.
//   set 0 : bindless Texture2D table (t0, space0)
//   set 1 : RWByteAddressBuffer      (u0, space1), the words
//   push  : RestoreStencilPush       (b0, space2), in target_readback_cs's layout
// The word at destOffset starts at 0 (the dispatch before zeroed it); this one zeroes the word at clearOffset for the next
// restore (another word: nothing here reads or ORs it).

struct RestoreStencilPush
{
    uint textureIndex;  // the colour target the restore reads
    uint width;         // the restore's rectangle (host pixels from 0, 0)
    uint height;
    uint scaleBits;     // asuint(the render scale the half-tile swap takes: depth_restore_ps.hlsl's g_Push.scale.x)
    uint destOffset;    // bytes: this restore's word
    uint clearOffset;   // bytes: the next restore's word, zeroed here
    uint noSwap;        // 1: the swap only exchanges the rectangle's columns (scale 1, whole 80-pixel tiles): the same OR
    uint pad;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<RestoreStencilPush> g_Push;
#else
ConstantBuffer<RestoreStencilPush> g_Push : register(b0, space2);
#endif

Texture2D<float4> g_Textures[] : register(t0, space0);
RWByteAddressBuffer g_Summary : register(u0, space1);

groupshared uint g_Bits;

// depth_restore_ps.hlsl's SwapHalfTile (port 428), the same arithmetic.
int SwapHalfTile(int host_x)
{
    const float scale = max(asfloat(g_Push.scaleBits), 1e-3);
    const int guest = int(floor(float(host_x) / scale));
    const int swapped = (guest % 80) < 40 ? guest + 40 : guest - 40;
    return host_x + int(round(float(swapped - guest) * scale));
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    if (gi == 0u)
        g_Bits = 0u;
    if (all(id == uint3(0u, 0u, 0u)))
        g_Summary.Store(g_Push.clearOffset, 0u);
    GroupMemoryBarrierWithGroupSync();
    uint bits = 0u;
    [unroll] for (uint i = 0u; i < 2u; ++i)
    {
        const uint x = id.x * 2u + i;
        if (x < g_Push.width)
        {
            const int sx = g_Push.noSwap != 0u ? int(x) : SwapHalfTile(int(x));
            [unroll] for (uint j = 0u; j < 2u; ++j)
            {
                const uint y = id.y * 2u + j;
                if (y < g_Push.height)
                {
                    const float4 c = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(sx, int(y), 0));
                    const uint4 b = uint4(round(saturate(c) * 255.0));  // depth_restore_ps.hlsl's bytes
                    const uint s = b.x | ((~b.x & 0xFFu) << 8);
                    bits |= (b.y | b.z | b.w) == 0u ? s : (s << 16);
                }
            }
        }
    }
    if (bits != 0u)
        InterlockedOr(g_Bits, bits);
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0u && g_Bits != 0u)
        g_Summary.InterlockedOr(g_Push.destOffset, g_Bits);
}
