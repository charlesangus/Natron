// Triangles whose vertices are pixel positions pulled from a storage buffer, filled either with the pixel of a
// source image under each fragment or with a flat colour, for the region recorder's raster tests.

StructuredBuffer<float2> regionRasterPositions;
StructuredBuffer<float> regionRasterSource;

struct RegionRasterParams
{
    float2 viewport;
    // The source pixel under attachment pixel (0, 0), relative to the source's first pixel.
    int2 origin;
    int2 sourceSize;
    uint sourceStride;
    uint sourceOffset;
    // 0 copies the source pixel, 1 writes colour.
    uint mode;
    uint pad0;
    uint pad1;
    uint pad2;
    float4 colour;
};
[[vk::push_constant]] ConstantBuffer<RegionRasterParams> params;

struct RegionRasterVarying
{
    float4 position : SV_Position;
};

[shader("vertex")]
RegionRasterVarying regionRasterVertex(uint vertex : SV_VulkanVertexID)
{
    // Vulkan's clip space has y pointing down, so pixel rows map onto attachment rows unflipped.
    const float2 p = regionRasterPositions[vertex];
    RegionRasterVarying o;
    o.position = float4(p / params.viewport * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 regionRasterFragment(RegionRasterVarying input) : SV_Target
{
    float4 result = params.colour;
    if (params.mode == 0u) {
        const int2 p = int2(input.position.xy) + params.origin;
        float4 pixel = float4(0.0, 0.0, 0.0, 0.0);
        if ((p.x >= 0) && (p.y >= 0) && (p.x < params.sourceSize.x) && (p.y < params.sourceSize.y)) {
            const uint base = params.sourceOffset + uint(p.y) * params.sourceStride + uint(p.x) * 4u;
            pixel = float4(regionRasterSource[base], regionRasterSource[base + 1u], regionRasterSource[base + 2u],
                           regionRasterSource[base + 3u]);
        }
        result = pixel;
    }
    return result;
}
