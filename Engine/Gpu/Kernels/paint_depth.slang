// The view depth of the nearest surface at each pixel of the paint camera, for the texel paint
// kernels to test visibility against as TextureProjection tests it against its z-buffer.

// x, y, z per point, in world space.
[[vk::binding(0, 0)]] StructuredBuffer<float> paintDepthPoints;
// Three point indices per triangle.
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintDepthTriangles;

// Row-vector matrices, as GfMatrix4d stores them: clip = (p, 1) * viewProjection, its rows row0 to
// row3. depthColumn is the third column of the world-to-camera matrix, so that the view depth is
// -dot((p, 1), depthColumn).
struct PaintDepthParams
{
    float4 row0;
    float4 row1;
    float4 row2;
    float4 row3;
    float4 depthColumn;
};
[[vk::push_constant]] ConstantBuffer<PaintDepthParams> paintDepth;

struct PaintDepthVarying
{
    float4 position : SV_Position;
    float depth : VIEWDEPTH;
};

[shader("vertex")]
PaintDepthVarying paintDepthVertex(uint vertex : SV_VulkanVertexID)
{
    const uint point = paintDepthTriangles[vertex];
    const float x = paintDepthPoints[3 * point];
    const float y = paintDepthPoints[3 * point + 1];
    const float z = paintDepthPoints[3 * point + 2];
    const float4 clip = x * paintDepth.row0 + y * paintDepth.row1 + z * paintDepth.row2 + paintDepth.row3;
    const float4 c = paintDepth.depthColumn;
    PaintDepthVarying o;
    // GfFrustum's projection puts the near and far planes at z = -w and w; Vulkan clips z to [0, w].
    // Vulkan's clip y points down, so row 0 of the map is the bottom of the view, as the CPU
    // z-buffer lays it out.
    o.position = float4(clip.x, clip.y, 0.5 * (clip.z + clip.w), clip.w);
    o.depth = -(x * c.x + y * c.y + z * c.z + c.w);
    return o;
}

[shader("fragment")]
float paintDepthFragment(PaintDepthVarying input) : SV_Target
{
    return input.depth;
}
