// Which drawn triangle the paint camera sees at each pixel, and where on it the pixel's centre lies,
// for paintview's lookups. It draws what the depth map draws, as that draws it.

// x, y, z per point, in world space.
[[vk::binding(0, 0)]] StructuredBuffer<float> paintViewPoints;
// Three point indices per triangle.
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintViewTriangles;

// viewProjection's rows, as paint_depth takes them.
struct PaintViewParams
{
    float4 row0;
    float4 row1;
    float4 row2;
    float4 row3;
};
[[vk::push_constant]] ConstantBuffer<PaintViewParams> paintViewCamera;

struct PaintViewVarying
{
    float4 position : SV_Position;
    float3 weights : WEIGHTS;
};

[shader("vertex")]
PaintViewVarying paintViewVertex(uint vertex : SV_VulkanVertexID)
{
    const uint point = paintViewTriangles[vertex];
    const float x = paintViewPoints[3 * point];
    const float y = paintViewPoints[3 * point + 1];
    const float z = paintViewPoints[3 * point + 2];
    const float4 clip = x * paintViewCamera.row0 + y * paintViewCamera.row1 + z * paintViewCamera.row2 + paintViewCamera.row3;
    const uint k = vertex % 3u;
    PaintViewVarying o;
    o.position = float4(clip.x, clip.y, 0.5 * (clip.z + clip.w), clip.w);
    o.weights = float3((k == 0u) ? 1.0 : 0.0, (k == 1u) ? 1.0 : 0.0, (k == 2u) ? 1.0 : 0.0);
    return o;
}

// (triangle + 1, then the weights of its corners 0, 1 and 2 as float bits).
[shader("fragment")]
uint4 paintViewFragment(PaintViewVarying input, uint primitive : SV_PrimitiveID) : SV_Target
{
    const float sum = input.weights.x + input.weights.y + input.weights.z;
    const float3 w = (sum > 0.0) ? input.weights / sum : input.weights;
    return uint4(primitive + 1u, asuint(w.x), asuint(w.y), asuint(w.z));
}
