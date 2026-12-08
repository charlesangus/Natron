// Resolves paint-space points through paintview, so that its lookups can be read back and checked.

import paintview;

[[vk::binding(0, 0)]] StructuredBuffer<uint> paintProbeMap;
[[vk::binding(1, 0)]] StructuredBuffer<float> paintProbeCamera;
[[vk::binding(2, 0)]] StructuredBuffer<float> paintProbePoints;
[[vk::binding(3, 0)]] StructuredBuffer<uint> paintProbeDrawn;
[[vk::binding(4, 0)]] StructuredBuffer<uint> paintProbeOwners;
[[vk::binding(5, 0)]] StructuredBuffer<float> paintProbeSt;
// x, y per point, in paint space.
[[vk::binding(6, 0)]] StructuredBuffer<float> paintProbeAt;
// Per point, 16 words: triangle + 1 (0 for a miss), the weights, position and st as float bits, the
// tile, then paintViewBilinear's x0, y0 and its wx, wy as float bits in a tile of `size` texels.
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> paintProbeOut;

struct PaintProbeParams
{
    uint count;
    int size;
    float viewWidth;
    float viewHeight;
};
[[vk::push_constant]] ConstantBuffer<PaintProbeParams> paintProbe;

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_view_probe(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    if (i >= paintProbe.count) {
        return;
    }
    const PaintViewHit hit = paintViewResolve(paintProbeMap, paintProbeCamera, paintProbePoints, paintProbeDrawn, paintProbeOwners,
                                              paintProbeSt, paintProbe.viewWidth, paintProbe.viewHeight, paintProbeAt[2u * i],
                                              paintProbeAt[2u * i + 1u]);
    const PaintViewBilinear b = paintViewBilinear(hit.tile, hit.st, paintProbe.size);
    const uint o = 16u * i;
    paintProbeOut[o] = hit.found ? hit.triangle + 1u : 0u;
    paintProbeOut[o + 1u] = asuint(hit.weights.x);
    paintProbeOut[o + 2u] = asuint(hit.weights.y);
    paintProbeOut[o + 3u] = asuint(hit.weights.z);
    paintProbeOut[o + 4u] = asuint(hit.position.x);
    paintProbeOut[o + 5u] = asuint(hit.position.y);
    paintProbeOut[o + 6u] = asuint(hit.position.z);
    paintProbeOut[o + 7u] = asuint(hit.st.x);
    paintProbeOut[o + 8u] = asuint(hit.st.y);
    paintProbeOut[o + 9u] = uint(hit.tile);
    paintProbeOut[o + 10u] = uint(b.x0);
    paintProbeOut[o + 11u] = uint(b.y0);
    paintProbeOut[o + 12u] = asuint(b.wx);
    paintProbeOut[o + 13u] = asuint(b.wy);
    paintProbeOut[o + 14u] = 0u;
    paintProbeOut[o + 15u] = 0u;
}
