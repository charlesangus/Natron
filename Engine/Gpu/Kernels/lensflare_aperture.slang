// Channel 0 of a region's input image packed into width x height floats, row 0 first, as the CPU reads an aperture
// input's image.

StructuredBuffer<float> source;
RWStructuredBuffer<float> packed;

struct ApertureImagePass
{
    uint width;
    uint height;
    uint offset;
    uint rowStride;
    uint nComps;
};
[[vk::push_constant]] ConstantBuffer<ApertureImagePass> pass;

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_aperture(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= pass.width || tid.y >= pass.height)
    {
        return;
    }
    packed[tid.y * pass.width + tid.x] = source[pass.offset + tid.y * pass.rowStride + tid.x * pass.nComps];
}
