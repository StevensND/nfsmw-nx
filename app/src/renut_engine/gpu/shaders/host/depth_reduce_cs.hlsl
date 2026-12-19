// nfsmw-nx (2026-12-08, nfsmw_tapados, docs/diseno-recorte-tapados.md): the scene's depth reduced for the CPU: each
// cell of g_Push.cell x g_Push.cell host texels gives its largest and smallest depth value. Which one is the farthest
// point depends on the game's depth convention (direct or reversed), which the CPU side measures; the occlusion test is
// conservative with the farthest one (an object is hidden only behind a cell's farthest point).
// Two floats a cell (largest, smallest), row after row, in the slot's buffer. Same layout as target_readback_cs (BuildTargetReadbackPipeline
// in video.cpp), with its push's eight words used as below.
//   set 0 : bindless Texture2D table (t0, space0): the scene's single-sampled depth view
//   set 1 : RWByteAddressBuffer      (u0, space1): the cells
//   push  : DepthReducePush          (b0, space2)
// nfsmw-nx (2026-12-11): one 8x8 group a cell, each thread its own texels (a step of 8 when the cell is scaled past 8),
// then the group's largest and smallest in shared memory. Before, one thread a cell read its 64 texels one after another
// (14,720 threads for 1280x736, each warp's loads 8 texels apart): the GPU went from 24.6 to 27.1 ms a frame with
// nfsmw_tapados = 2. The same two values a cell.

struct DepthReducePush
{
    uint textureIndex;
    uint width;   // host texels of the depth target
    uint height;
    uint cellsX;
    uint cellsY;
    uint cell;    // host texels a cell side
    uint pad0;
    uint pad1;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<DepthReducePush> g_Push;
#else
ConstantBuffer<DepthReducePush> g_Push : register(b0, space2);
#endif

Texture2D<float> g_Depth[] : register(t0, space0);
RWByteAddressBuffer g_Cells : register(u0, space1);

groupshared float g_Far[64];
groupshared float g_Near[64];

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint lane : SV_GroupIndex)
{
    if (group.x >= g_Push.cellsX || group.y >= g_Push.cellsY)
        return;  // (the whole group: no barrier is left waiting)
    const uint index = NonUniformResourceIndex(g_Push.textureIndex);
    const uint x0 = group.x * g_Push.cell, y0 = group.y * g_Push.cell;
    const uint x1 = min(x0 + g_Push.cell, g_Push.width), y1 = min(y0 + g_Push.cell, g_Push.height);
    float far_depth = 0.0, near_depth = 2.0;
    for (uint y = y0 + thread.y; y < y1; y += 8)
    {
        for (uint x = x0 + thread.x; x < x1; x += 8)
        {
            const float d = g_Depth[index].Load(int3(int(x), int(y), 0));
            far_depth = max(far_depth, d);
            near_depth = min(near_depth, d);
        }
    }
    g_Far[lane] = far_depth;
    g_Near[lane] = near_depth;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint step = 32; step > 0; step >>= 1)
    {
        if (lane < step)
        {
            g_Far[lane] = max(g_Far[lane], g_Far[lane + step]);
            g_Near[lane] = min(g_Near[lane], g_Near[lane + step]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0)
    {
        const uint at = (group.y * g_Push.cellsX + group.x) * 8u;
        g_Cells.Store2(at, uint2(asuint(g_Far[0]), asuint(g_Near[0])));
    }
}
